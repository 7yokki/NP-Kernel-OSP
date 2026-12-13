#include <npk/log.h>
#include <npk/netdev.h>
#include <npk/netstack.h>
#include <npk/socket.h>
#include <npk/process.h>
#include <npk/string.h>
#include <npk/timer.h>

#include <lwip/dhcp.h>
#include <lwip/dns.h>
#include <lwip/etharp.h>
#include <lwip/err.h>
#include <lwip/init.h>
#include <lwip/inet_chksum.h>
#include <lwip/ip4_addr.h>
#include <lwip/ip_addr.h>
#include <lwip/netif.h>
#include <lwip/pbuf.h>
#include <lwip/prot/icmp.h>
#include <lwip/raw.h>
#include <lwip/sys.h>
#include <lwip/tcp.h>
#include <lwip/timeouts.h>
#include <netif/ethernet.h>

#define NETSTACK_MAX_INTERFACES NPK_NETDEV_MAX
#ifndef NPK_NET_BOOT_SELFTEST
#define NPK_NET_BOOT_SELFTEST 0
#endif
#define NETSTACK_EAGAIN 11
#define NETSTACK_ENETDOWN 100
#define NETSTACK_ETIMEDOUT 110
#define NETSTACK_EHOSTUNREACH 113
#define NETSTACK_DNS_MAX_HOSTNAME 253U
#define NETSTACK_DNS_MAX_TIMEOUT_TICKS 300U
#define NETSTACK_TCP_HTTP_RX_MAX 1024U
#define NETSTACK_TCP_HTTP_LINE_MAX 128U
#define NETSTACK_TCP_HTTP_TIMEOUT_MAX_TICKS 1000U
static struct netif interfaces[NETSTACK_MAX_INTERFACES];
static size_t interface_count;
static bool initialized;
static bool dhcp_bound_logged[NETSTACK_MAX_INTERFACES];
static bool dhcp_pending_logged[NETSTACK_MAX_INTERFACES];
static bool worker_started_logged;
static bool worker_counters_logged;
static uint32_t worker_started_ms;
static uint32_t worker_entry_count;
static uint32_t worker_cycle_count;
static uint32_t worker_last_stage;
static uint32_t worker_heartbeat_count;
static volatile uint8_t netstack_lock_flag;
static struct raw_pcb *ping_pcb;
static struct netif *ping_interface;
static uint8_t ping_target[4];
static uint16_t ping_sequence;
static uint64_t ping_deadline;
static bool ping_active;
static bool ping_reply_received;
static bool ping_waiting;
static bool ping_callback_logged;
static bool ping_success_logged;
typedef struct {
    bool in_use;
    bool waiting;
    bool done;
    bool found;
    ip4_addr_t address;
} dns_wait_state_t;
static dns_wait_state_t dns_wait_state;
typedef struct {
    struct tcp_pcb *pcb;
    bool in_use;
    volatile bool done;
    volatile int result;
    size_t rx_length;
    uint8_t rx_buffer[NETSTACK_TCP_HTTP_RX_MAX];
    char status_line[NETSTACK_TCP_HTTP_LINE_MAX];
} tcp_http_state_t;
static tcp_http_state_t tcp_http_state;
static bool first_lwip_input_logged;
static bool first_lwip_input_returned;
#if NPK_NET_BOOT_SELFTEST
static bool ping_selftest_started;
static bool ping_selftest_done;
static bool ping_selftest_succeeded;
static bool dns_selftest_started;
static bool dns_selftest_done;
static bool dhcp_dns_verified;
static uint8_t ping_selftest_target[4];
#endif
static const uint8_t ping_identifier[2] = {0x4e, 0x50};

static void netstack_lock(void) {
    while (__atomic_test_and_set(&netstack_lock_flag, __ATOMIC_ACQUIRE))
        __asm__ volatile("pause");
}

static void netstack_unlock(void) {
    __atomic_clear(&netstack_lock_flag, __ATOMIC_RELEASE);
}

static struct netif *interface_for_device(npk_netdev_t *device) {
    for (size_t i = 0; i < interface_count; ++i)
        if (interfaces[i].state == device) return &interfaces[i];
    return NULL;
}

static u8_t ping_receive(void *argument, struct raw_pcb *pcb, struct pbuf *packet,
                         const ip_addr_t *source) {
    (void)argument;
    (void)pcb;
    (void)source;
    uint8_t header[8];
    if (!packet || packet->tot_len < sizeof(header)) return 0;
    uint16_t icmp_offset = 0;
    uint8_t first_byte;
    if (pbuf_copy_partial(packet, &first_byte, sizeof(first_byte), 0) != sizeof(first_byte))
        return 0;
    if ((first_byte >> 4) == 4U) {
        uint16_t ip_header_length = (uint16_t)(first_byte & 0x0fU) * 4U;
        if (ip_header_length < 20U ||
            packet->tot_len < ip_header_length + sizeof(header)) return 0;
        icmp_offset = ip_header_length;
    }
    if (pbuf_copy_partial(packet, header, sizeof(header), icmp_offset) != sizeof(header))
        return 0;
    if (!ping_callback_logged) {
        ping_callback_logged = true;
        LOG_INFOF("net", "ICMP raw callback length", packet->tot_len);
        LOG_INFOF("net", "ICMP raw callback type/code",
                  ((uint64_t)header[0] << 8) | header[1]);
        LOG_INFOF("net", "ICMP raw callback identifier",
                  ((uint64_t)header[4] << 8) | header[5]);
        LOG_INFOF("net", "ICMP raw callback sequence",
                  ((uint64_t)header[6] << 8) | header[7]);
    }
    if (!ping_active || !source || !IP_IS_V4(source) ||
        memcmp(&ip_2_ip4(source)->addr, ping_target, sizeof(ping_target)) != 0) return 0;
    if (header[0] == ICMP_ER && header[1] == 0 &&
        header[4] == ping_identifier[0] && header[5] == ping_identifier[1] &&
        header[6] == (uint8_t)(ping_sequence >> 8) &&
        header[7] == (uint8_t)ping_sequence) {
        ping_reply_received = true;
        if (!ping_success_logged) {
            ping_success_logged = true;
            log_message(LOG_INFO, "net", "ping_success: ICMP Echo Reply matched");
        }
    }
    /* Keep the packet available to lwIP's ICMP input path. */
    return 0;
}

static void ping_release(void) {
    if (ping_pcb) {
        raw_recv(ping_pcb, NULL, NULL);
        raw_remove(ping_pcb);
        ping_pcb = NULL;
    }
    ping_interface = NULL;
    ping_active = false;
    ping_waiting = false;
}

static void log_worker_counters(void) {
    if (worker_counters_logged) return;
    worker_counters_logged = true;
    for (size_t i = 0; i < interface_count; ++i) {
        npk_netdev_t *device = (npk_netdev_t *)interfaces[i].state;
        if (!device) continue;
        LOG_INFOF("net", "RX packet counter", device->rx_packets);
        LOG_INFOF("net", "TX packet counter", device->tx_packets);
        LOG_INFOF("net", "RX drop counter", device->rx_dropped);
        LOG_INFOF("net", "TX error counter", device->tx_errors);
    }
}

int netstack_ping_once(const uint8_t destination[4], uint64_t timeout_ticks) {
    if (!destination || timeout_ticks == 0) return -22;
    if (!initialized || !interface_count) return -19;
    if (ping_active) {
        if (memcmp(destination, ping_target, sizeof(ping_target)) != 0) return -16;
        if (!ping_interface || !netif_is_link_up(ping_interface)) {
            ping_release();
            return -NETSTACK_ENETDOWN;
        }
        if (ping_reply_received) {
            ping_release();
            return 0;
        }
        if ((int64_t)(timer_ticks() - ping_deadline) >= 0) {
            ip4_addr_t target;
            struct eth_addr *hardware_address = NULL;
            const ip4_addr_t *resolved_address = NULL;
            memcpy(&target.addr, ping_target, sizeof(target.addr));
            bool arp_resolved = etharp_find_addr(ping_interface, &target,
                                                  &hardware_address,
                                                  &resolved_address) >= 0;
            ping_release();
            return arp_resolved ? -NETSTACK_ETIMEDOUT : -NETSTACK_EHOSTUNREACH;
        }
        return -NETSTACK_EAGAIN;
    }
    struct netif *interface = NULL;
    for (size_t i = 0; i < interface_count; ++i) {
        if (interfaces[i].state && ((npk_netdev_t *)interfaces[i].state)->link_up) {
            interface = &interfaces[i];
            break;
        }
    }
    if (!interface) return -NETSTACK_ENETDOWN;
    ping_pcb = raw_new(IP_PROTO_ICMP);
    if (!ping_pcb) return -12;
    raw_recv(ping_pcb, ping_receive, NULL);
    ping_sequence++;
    memcpy(ping_target, destination, sizeof(ping_target));
    ping_reply_received = false;
    ping_callback_logged = false;
    ping_success_logged = false;
    ping_deadline = timer_ticks() + timeout_ticks;
    ping_interface = interface;
    ping_active = true;

    uint8_t echo[8] = {ICMP_ECHO, 0, 0, 0,
                       ping_identifier[0], ping_identifier[1],
                       (uint8_t)(ping_sequence >> 8), (uint8_t)ping_sequence};
    /* inet_chksum returns wire-order bytes on this little-endian lwIP target. */
    u16_t checksum = inet_chksum(echo, sizeof(echo));
    memcpy(echo + 2, &checksum, sizeof(checksum));
    struct pbuf *packet = pbuf_alloc(PBUF_IP, sizeof(echo), PBUF_RAM);
    if (!packet) {
        ping_release();
        return -12;
    }
    if (pbuf_take(packet, echo, sizeof(echo)) != ERR_OK) {
        pbuf_free(packet);
        ping_release();
        return -12;
    }
    ip4_addr_t destination_v4;
    memcpy(&destination_v4.addr, destination, sizeof(destination_v4.addr));
    ip_addr_t destination_ip;
    ip_addr_copy_from_ip4(destination_ip, destination_v4);
    err_t send_result = raw_sendto(ping_pcb, packet, &destination_ip);
    pbuf_free(packet);
    if (send_result != ERR_OK) {
        ping_release();
        return -NETSTACK_EHOSTUNREACH;
    }
    LOG_INFOF("net", "ICMP echo request queued sequence", ping_sequence);
    ping_waiting = true;
    while (!ping_reply_received &&
           (int64_t)(timer_ticks() - ping_deadline) < 0) {
        netdev_poll_all();
        netstack_poll();
        if (ping_reply_received ||
            (int64_t)(timer_ticks() - ping_deadline) >= 0) break;
        /* netstack_poll is called under the sole-worker lock. Sleep for the
         * next PIT tick without yielding that locked continuation to another
         * thread; the timer IRQ will wake this polling loop. */
        __asm__ volatile ("sti; hlt; cli" ::: "memory");
    }
    bool reply_received = ping_reply_received;
    ip4_addr_t target;
    struct eth_addr *hardware_address = NULL;
    const ip4_addr_t *resolved_address = NULL;
    memcpy(&target.addr, ping_target, sizeof(target.addr));
    bool arp_resolved = etharp_find_addr(ping_interface, &target,
                                         &hardware_address,
                                         &resolved_address) >= 0;
    ping_release();
    if (reply_received) {
        log_worker_counters();
        return 0;
    }
    return arp_resolved ? -NETSTACK_ETIMEDOUT : -NETSTACK_EHOSTUNREACH;
}

static err_t netif_initialize(struct netif *interface) {
    npk_netdev_t *device = (npk_netdev_t *)interface->state;
    if (!device) return ERR_ARG;
    interface->name[0] = 'n';
    interface->name[1] = 'p';
    interface->mtu = device->mtu;
    interface->hwaddr_len = 6;
    memcpy(interface->hwaddr, device->mac, sizeof(device->mac));
    interface->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET;
    interface->output = etharp_output;
    interface->linkoutput = NULL;
    return ERR_OK;
}

static err_t link_output(struct netif *interface, struct pbuf *packet) {
    if (!interface || !packet || packet->tot_len < 14U ||
        packet->tot_len > NPK_NETDEV_FRAME_MAX) return ERR_BUF;
    npk_netdev_t *device = (npk_netdev_t *)interface->state;
    if (!device) return ERR_IF;
    uint8_t frame[NPK_NETDEV_FRAME_MAX];
    u16_t copied = pbuf_copy_partial(packet, frame, packet->tot_len, 0);
    if (copied != packet->tot_len) return ERR_BUF;
    return netdev_transmit(device, frame, copied) == 0 ? ERR_OK : ERR_IF;
}

static err_t netif_setup(struct netif *interface) {
    err_t result = netif_initialize(interface);
    if (result != ERR_OK) return result;
    interface->linkoutput = link_output;
    return ERR_OK;
}

static void receive_frame(npk_netdev_t *device, const uint8_t *frame,
                          size_t length, void *context) {
    (void)context;
    struct netif *interface = interface_for_device(device);
    if (!interface || length > UINT16_MAX) return;
    struct pbuf *packet = pbuf_alloc(PBUF_RAW, (u16_t)length, PBUF_POOL);
    if (!packet) {
        ++device->rx_dropped;
        return;
    }
    if (pbuf_take(packet, frame, (u16_t)length) != ERR_OK) {
        pbuf_free(packet);
        ++device->rx_dropped;
        return;
    }
    if (!first_lwip_input_logged) {
        first_lwip_input_logged = true;
        LOG_INFOF("net", "first lwIP RX input begin bytes", length);
    }
    err_t input_result = interface->input(packet, interface);
    if (first_lwip_input_logged && !first_lwip_input_returned) {
        first_lwip_input_returned = true;
        log_message(LOG_INFO, "net", "first lwIP RX input returned");
    }
    if (input_result != ERR_OK) {
        LOG_WARNF("net", "lwIP rejected Ethernet frame error", (uint64_t)(uint32_t)input_result);
        pbuf_free(packet);
        ++device->rx_dropped;
    }
}

bool netstack_init(void) {
    if (initialized) return true;
    if (netdev_count() == 0) return false;

    lwip_init();
    interface_count = 0;
    memset(dhcp_bound_logged, 0, sizeof(dhcp_bound_logged));
    memset(dhcp_pending_logged, 0, sizeof(dhcp_pending_logged));
    for (size_t index = 0; index < netdev_count() &&
                            interface_count < NETSTACK_MAX_INTERFACES; ++index) {
        npk_netdev_t *device = netdev_at(index);
        if (!device || !device->active) continue;

        ip4_addr_t address = {0};
        ip4_addr_t netmask = {0};
        ip4_addr_t gateway = {0};
        struct netif *interface = netif_add(&interfaces[interface_count],
                                            &address, &netmask, &gateway,
                                            device, netif_setup, ethernet_input);
        if (!interface) {
            LOG_WARNF("net", "lwIP netif registration failed", index);
            continue;
        }
        netif_set_default(interface);
        netif_set_up(interface);
        if (device->link_up) netif_set_link_up(interface);
        else netif_set_link_down(interface);
        log_message(LOG_INFO, "net", device->link_up ? "link up" : "link down");
        err_t dhcp_result = dhcp_start(interface);
        if (dhcp_result != ERR_OK)
            LOG_WARNF("net", "DHCP client start failed", (uint64_t)(uint32_t)dhcp_result);
        ++interface_count;
        LOG_INFOF("net", "registered Ethernet interface", index);
    }

    if (interface_count == 0) return false;
    netdev_set_rx_handler(receive_frame, NULL);
    initialized = true;
    LOG_INFOF("net", "lwIP initialized; DHCP is active", interface_count);
    return true;
}

static size_t append_u8_decimal(char *buffer, size_t capacity, size_t length,
                                uint8_t value) {
    char digits[3];
    size_t count = 0;
    do {
        digits[count++] = (char)('0' + value % 10U);
        value = (uint8_t)(value / 10U);
    } while (value && count < sizeof(digits));
    if (length > capacity || count > capacity - length) return SIZE_MAX;
    while (count) buffer[length++] = digits[--count];
    return length;
}

static size_t append_ipv4(char *buffer, size_t capacity, size_t length,
                          const ip4_addr_t *address) {
    if (!address) return SIZE_MAX;
    /* lwIP stores network-order bytes in little-endian memory. */
    const uint8_t *octets = (const uint8_t *)&address->addr;
    for (size_t i = 0; i < 4U; ++i) {
        if (i) {
            if (length >= capacity) return SIZE_MAX;
            buffer[length++] = '.';
        }
        length = append_u8_decimal(buffer, capacity, length, octets[i]);
        if (length == SIZE_MAX) return SIZE_MAX;
    }
    return length;
}

static bool dns_hostname_copy(const char *hostname, char output[NETSTACK_DNS_MAX_HOSTNAME + 1U]) {
    if (!hostname) return false;
    size_t length = 0;
    size_t label_length = 0;
    while (length <= NETSTACK_DNS_MAX_HOSTNAME) {
        unsigned char character = (unsigned char)hostname[length];
        if (!character) break;
        if (length == NETSTACK_DNS_MAX_HOSTNAME) return false;
        if (character == '.') {
            if (!label_length || label_length > 63U || output[length - 1U] == '-') return false;
            label_length = 0;
        } else {
            bool alphanumeric = (character >= 'a' && character <= 'z') ||
                                (character >= 'A' && character <= 'Z') ||
                                (character >= '0' && character <= '9');
            if (!alphanumeric && character != '-') return false;
            if (!label_length && character == '-') return false;
            if (++label_length > 63U) return false;
        }
        output[length++] = (char)character;
    }
    if (!length || !label_length || output[length - 1U] == '-') return false;
    output[length] = '\0';
    return true;
}

static void netstack_dns_found_callback(const char *name, const ip_addr_t *address,
                                       void *argument) {
    (void)name;
    dns_wait_state_t *state = (dns_wait_state_t *)argument;
    if (state != &dns_wait_state) return;
    state->in_use = false;
    if (!state->waiting) return; /* A timed-out query may complete later. */
    state->done = true;
    state->found = address && IP_IS_V4(address) && !ip_addr_isany(address);
    if (state->found)
        memcpy(&state->address.addr, &ip_2_ip4(address)->addr, sizeof(state->address.addr));
}

#if NPK_NET_BOOT_SELFTEST
static bool verify_dhcp_dns_server(void) {
    const ip_addr_t *server = dns_getserver(0);
    if (!server || !IP_IS_V4(server) || ip_addr_isany(server)) {
        log_message(LOG_WARN, "net", "DHCP DNS server missing from lwIP table");
        return false;
    }
    ip4_addr_t address;
    memcpy(&address.addr, &ip_2_ip4(server)->addr, sizeof(address.addr));
    char line[64];
    const char *prefix = "DHCP DNS server=";
    size_t length = 0;
    while (*prefix && length < sizeof(line)) line[length++] = *prefix++;
    length = append_ipv4(line, sizeof(line) - 1U, length, &address);
    if (length == SIZE_MAX || length >= sizeof(line)) return false;
    line[length] = '\0';
    log_message(LOG_INFO, "net", line);
    static const uint8_t expected[4] = {10, 0, 2, 3};
    return memcmp(&address.addr, expected, sizeof(expected)) == 0;
}
#endif

int netstack_dns_resolve(const char *hostname, uint32_t *out_ipv4_be,
                         uint32_t timeout_ticks) {
    char bounded_hostname[NETSTACK_DNS_MAX_HOSTNAME + 1U];
    if (!out_ipv4_be || !dns_hostname_copy(hostname, bounded_hostname) || !timeout_ticks)
        return NETSTACK_DNS_ERR_INVALID;
    *out_ipv4_be = 0;

    bool link_up = false;
    if (initialized) {
        for (size_t i = 0; i < interface_count; ++i) {
            npk_netdev_t *device = (npk_netdev_t *)interfaces[i].state;
            if (device && device->link_up && netif_is_link_up(&interfaces[i])) {
                link_up = true;
                break;
            }
        }
    }
    if (!link_up) return NETSTACK_DNS_ERR_LINK_DOWN;
    const ip_addr_t *server = dns_getserver(0);
    if (!server || !IP_IS_V4(server) || ip_addr_isany(server))
        return NETSTACK_DNS_ERR_NO_SERVER;
    if (dns_wait_state.in_use) return NETSTACK_DNS_ERR_BUSY;
    if (timeout_ticks > NETSTACK_DNS_MAX_TIMEOUT_TICKS)
        timeout_ticks = NETSTACK_DNS_MAX_TIMEOUT_TICKS;

    ip_addr_t resolved_address;
    memset(&resolved_address, 0, sizeof(resolved_address));
    dns_wait_state.in_use = true;
    dns_wait_state.waiting = true;
    dns_wait_state.done = false;
    dns_wait_state.found = false;
    err_t result = dns_gethostbyname(bounded_hostname, &resolved_address,
                                    netstack_dns_found_callback, &dns_wait_state);
    if (result == ERR_OK) {
        dns_wait_state.in_use = false;
        dns_wait_state.waiting = false;
        if (!IP_IS_V4(&resolved_address) || ip_addr_isany(&resolved_address))
            return NETSTACK_DNS_ERR_LOOKUP;
        memcpy(out_ipv4_be, &ip_2_ip4(&resolved_address)->addr, sizeof(*out_ipv4_be));
        return NETSTACK_DNS_OK;
    }
    if (result != ERR_INPROGRESS) {
        dns_wait_state.in_use = false;
        dns_wait_state.waiting = false;
        return NETSTACK_DNS_ERR_LOOKUP;
    }

    uint64_t deadline = timer_ticks() + timeout_ticks;
    while (!dns_wait_state.done && (int64_t)(timer_ticks() - deadline) < 0) {
        netdev_poll_all();
        netstack_poll();
        if (dns_wait_state.done || (int64_t)(timer_ticks() - deadline) >= 0) break;
        /* Keep the NO_SYS lwIP owner; do not yield this locked continuation. */
        __asm__ volatile("sti; hlt; cli" ::: "memory");
    }
    dns_wait_state.waiting = false;
    if (!dns_wait_state.done) return NETSTACK_DNS_ERR_TIMEOUT;
    if (!dns_wait_state.found) return NETSTACK_DNS_ERR_LOOKUP;
    memcpy(out_ipv4_be, &dns_wait_state.address.addr, sizeof(*out_ipv4_be));
    return NETSTACK_DNS_OK;
}

static void tcp_http_finish(tcp_http_state_t *state, int result) {
    if (!state->done) {
        state->result = result;
        state->done = true;
    }
}

static bool tcp_http_link_up(void) {
    for (size_t i = 0; i < interface_count; ++i) {
        npk_netdev_t *device = (npk_netdev_t *)interfaces[i].state;
        if (device && device->link_up && netif_is_link_up(&interfaces[i])) return true;
    }
    return false;
}

static void tcp_http_error_callback(void *argument, err_t error) {
    tcp_http_state_t *state = (tcp_http_state_t *)argument;
    if (state != &tcp_http_state) return;
    state->pcb = NULL; /* lwIP has already freed the PCB before this callback. */
    if (!state->done)
        tcp_http_finish(state, error == ERR_RST ? NETSTACK_TCP_HTTP_ERR_RESET :
                                                 NETSTACK_TCP_HTTP_ERR_CONNECTION);
}

static bool tcp_http_parse_status(tcp_http_state_t *state, size_t line_length) {
    if (line_length && state->rx_buffer[line_length - 1U] == '\r') --line_length;
    if (line_length < 12U || line_length >= sizeof(state->status_line)) return false;
    bool version_ok = memcmp(state->rx_buffer, "HTTP/1.0 ", 9U) == 0 ||
                      memcmp(state->rx_buffer, "HTTP/1.1 ", 9U) == 0;
    if (!version_ok || (line_length > 12U && state->rx_buffer[12] != ' ')) return false;
    if (state->rx_buffer[9] < '1' || state->rx_buffer[9] > '5' ||
        state->rx_buffer[10] < '0' || state->rx_buffer[10] > '9' ||
        state->rx_buffer[11] < '0' || state->rx_buffer[11] > '9') return false;
    for (size_t i = 0; i < line_length; ++i)
        if (state->rx_buffer[i] < 0x20U || state->rx_buffer[i] > 0x7eU) return false;
    memcpy(state->status_line, state->rx_buffer, line_length);
    state->status_line[line_length] = '\0';
    tcp_http_finish(state, NETSTACK_TCP_HTTP_OK);
    return true;
}

static err_t tcp_http_receive_callback(void *argument, struct tcp_pcb *pcb,
                                       struct pbuf *packet, err_t error) {
    tcp_http_state_t *state = (tcp_http_state_t *)argument;
    if (state != &tcp_http_state) {
        if (packet) pbuf_free(packet);
        return ERR_OK;
    }
    if (error != ERR_OK) {
        if (packet) pbuf_free(packet);
        tcp_http_finish(state, error == ERR_RST ? NETSTACK_TCP_HTTP_ERR_RESET :
                                                 NETSTACK_TCP_HTTP_ERR_CONNECTION);
        return ERR_OK;
    }
    if (!packet) {
        if (!state->done) tcp_http_finish(state, NETSTACK_TCP_HTTP_ERR_CONNECTION);
        return ERR_OK;
    }

    size_t previous_length = state->rx_length;
    size_t available = sizeof(state->rx_buffer) - state->rx_length;
    size_t copy_length = packet->tot_len < available ? packet->tot_len : available;
    u16_t copied = pbuf_copy_partial(packet, state->rx_buffer + state->rx_length,
                                     (u16_t)copy_length, 0);
    if (copied != copy_length) {
        tcp_http_finish(state, NETSTACK_TCP_HTTP_ERR_RESPONSE);
    } else {
        state->rx_length += copied;
        size_t newline = SIZE_MAX;
        for (size_t i = previous_length; i < state->rx_length; ++i) {
            if (state->rx_buffer[i] == '\n') {
                newline = i;
                break;
            }
        }
        if (newline != SIZE_MAX) {
            if (!tcp_http_parse_status(state, newline))
                tcp_http_finish(state, NETSTACK_TCP_HTTP_ERR_RESPONSE);
        } else if (copy_length < packet->tot_len ||
                   state->rx_length == sizeof(state->rx_buffer)) {
            tcp_http_finish(state, NETSTACK_TCP_HTTP_ERR_RESPONSE);
        }
    }
    tcp_recved(pcb, packet->tot_len);
    pbuf_free(packet);
    return ERR_OK;
}

static err_t tcp_http_connected_callback(void *argument, struct tcp_pcb *pcb,
                                         err_t error) {
    tcp_http_state_t *state = (tcp_http_state_t *)argument;
    static const char request[] =
        "GET / HTTP/1.0\r\nHost: example.com\r\nConnection: close\r\n\r\n";
    if (state != &tcp_http_state) return ERR_ABRT;
    if (error != ERR_OK) {
        tcp_http_finish(state, NETSTACK_TCP_HTTP_ERR_CONNECTION);
        return ERR_OK;
    }
    err_t result = tcp_write(pcb, request, (u16_t)(sizeof(request) - 1U),
                             TCP_WRITE_FLAG_COPY);
    if (result == ERR_OK) result = tcp_output(pcb);
    if (result != ERR_OK) {
        tcp_http_finish(state, NETSTACK_TCP_HTTP_ERR_CONNECTION);
        tcp_abort(pcb);
        state->pcb = NULL;
        return ERR_ABRT;
    }
    return ERR_OK;
}

static int tcp_http_cleanup(void) {
    struct tcp_pcb *pcb = tcp_http_state.pcb;
    if (!pcb) return NETSTACK_TCP_HTTP_OK;
    /* Detach callbacks before closing; lwIP owns any graceful-close PCB tail. */
    tcp_http_state.pcb = NULL;
    tcp_arg(pcb, NULL);
    tcp_recv(pcb, NULL);
    tcp_err(pcb, NULL);
    err_t close_result = tcp_close(pcb);
    if (close_result != ERR_OK) {
        tcp_abort(pcb);
        return NETSTACK_TCP_HTTP_ERR_CONNECTION;
    }
    return NETSTACK_TCP_HTTP_OK;
}

int netstack_tcp_http_probe(uint32_t destination_ipv4_be,
                            uint32_t timeout_ticks) {
    if (!destination_ipv4_be || !timeout_ticks) return NETSTACK_TCP_HTTP_ERR_INVALID;
    if (!tcp_http_link_up()) return NETSTACK_TCP_HTTP_ERR_LINK_DOWN;
    if (tcp_http_state.in_use) return NETSTACK_TCP_HTTP_ERR_BUSY;
    if (timeout_ticks > NETSTACK_TCP_HTTP_TIMEOUT_MAX_TICKS)
        timeout_ticks = NETSTACK_TCP_HTTP_TIMEOUT_MAX_TICKS;

    memset(&tcp_http_state, 0, sizeof(tcp_http_state));
    tcp_http_state.in_use = true;
    tcp_http_state.result = NETSTACK_TCP_HTTP_ERR_CONNECTION;
    struct tcp_pcb *pcb = tcp_new();
    if (!pcb) {
        tcp_http_state.in_use = false;
        return NETSTACK_TCP_HTTP_ERR_MEMORY;
    }
    tcp_http_state.pcb = pcb;
    tcp_arg(pcb, &tcp_http_state);
    tcp_err(pcb, tcp_http_error_callback);
    tcp_recv(pcb, tcp_http_receive_callback);

    ip4_addr_t destination;
    memcpy(&destination.addr, &destination_ipv4_be, sizeof(destination.addr));
    ip_addr_t remote_address;
    ip_addr_copy_from_ip4(remote_address, destination);
    err_t connect_result = tcp_connect(pcb, &remote_address, 80U,
                                       tcp_http_connected_callback);
    if (connect_result != ERR_OK) {
        tcp_http_state.result = NETSTACK_TCP_HTTP_ERR_CONNECTION;
        tcp_http_state.done = true;
    } else {
        uint64_t deadline = timer_ticks() + timeout_ticks;
        while (!tcp_http_state.done) {
            if (!tcp_http_link_up()) {
                tcp_http_finish(&tcp_http_state, NETSTACK_TCP_HTTP_ERR_LINK_DOWN);
                break;
            }
            if ((int64_t)(timer_ticks() - deadline) >= 0) {
                tcp_http_finish(&tcp_http_state, NETSTACK_TCP_HTTP_ERR_TIMEOUT);
                break;
            }
            netdev_poll_all();
            netstack_poll();
            if (tcp_http_state.done) break;
            if (!tcp_http_link_up()) {
                tcp_http_finish(&tcp_http_state, NETSTACK_TCP_HTTP_ERR_LINK_DOWN);
                break;
            }
            if ((int64_t)(timer_ticks() - deadline) >= 0) {
                tcp_http_finish(&tcp_http_state, NETSTACK_TCP_HTTP_ERR_TIMEOUT);
                break;
            }
            __asm__ volatile("sti; hlt; cli" ::: "memory");
        }
    }

    int result = tcp_http_state.result;
    int cleanup_result = tcp_http_cleanup();
    if (result == NETSTACK_TCP_HTTP_OK && cleanup_result != NETSTACK_TCP_HTTP_OK)
        result = cleanup_result;
    if (result == NETSTACK_TCP_HTTP_OK) {
        char line[NETSTACK_TCP_HTTP_LINE_MAX + 32U];
        const char *prefix = "tcp_http_success: ";
        size_t length = 0;
        while (*prefix && length < sizeof(line)) line[length++] = *prefix++;
        size_t status_length = strlen(tcp_http_state.status_line);
        if (status_length > sizeof(line) - length - 1U)
            result = NETSTACK_TCP_HTTP_ERR_RESPONSE;
        else {
            memcpy(line + length, tcp_http_state.status_line, status_length);
            length += status_length;
            line[length] = '\0';
            log_message(LOG_INFO, "net", line);
        }
    }
    tcp_http_state.in_use = false;
    return result;
}

static void log_dhcp_bound(const struct netif *interface) {
    char line[128];
    size_t length = 0;
    const ip4_addr_t *address = netif_ip4_addr(interface);
    const ip4_addr_t *mask = netif_ip4_netmask(interface);
    const ip4_addr_t *gateway = netif_ip4_gw(interface);
    const char *prefix = "DHCP bound IP=";
    while (*prefix && length < sizeof(line)) line[length++] = *prefix++;
    length = append_ipv4(line, sizeof(line), length, address);
    if (length == SIZE_MAX || length >= sizeof(line)) return;
    const char *mask_label = " mask=";
    while (*mask_label && length < sizeof(line)) line[length++] = *mask_label++;
    length = append_ipv4(line, sizeof(line), length, mask);
    if (length == SIZE_MAX || length >= sizeof(line)) return;
    const char *gateway_label = " gw=";
    while (*gateway_label && length < sizeof(line)) line[length++] = *gateway_label++;
    length = append_ipv4(line, sizeof(line) - 1U, length, gateway);
    if (length == SIZE_MAX || length >= sizeof(line)) return;
    line[length] = '\0';
    log_message(LOG_INFO, "net", line);
}

void netstack_poll(void) {
    if (!initialized) return;
    sys_check_timeouts();
    for (size_t i = 0; i < interface_count; ++i) {
        npk_netdev_t *device = (npk_netdev_t *)interfaces[i].state;
        if (device && device->link_up != netif_is_link_up(&interfaces[i])) {
            if (device->link_up) netif_set_link_up(&interfaces[i]);
            else netif_set_link_down(&interfaces[i]);
            log_message(LOG_INFO, "net", device->link_up ? "link up" : "link down");
        }
        const ip4_addr_t *address = netif_ip4_addr(&interfaces[i]);
        if (!dhcp_bound_logged[i] && !ip4_addr_isany_val(*address)) {
            dhcp_bound_logged[i] = true;
            log_dhcp_bound(&interfaces[i]);
#if NPK_NET_BOOT_SELFTEST
            dhcp_dns_verified = verify_dhcp_dns_server();
            const ip4_addr_t *gateway = netif_ip4_gw(&interfaces[i]);
            memcpy(ping_selftest_target, &gateway->addr, sizeof(ping_selftest_target));
            if (ping_selftest_target[0] || ping_selftest_target[1] ||
                ping_selftest_target[2] || ping_selftest_target[3]) {
                ping_selftest_started = true;
                log_message(LOG_INFO, "net", "gateway ARP+ICMP self-test started");
            } else {
                ping_selftest_done = true;
                log_message(LOG_WARN, "net", "gateway unavailable; ping self-test skipped");
            }
#endif
        } else if (!dhcp_bound_logged[i] && !dhcp_pending_logged[i] &&
                   worker_started_logged && (uint32_t)(sys_now() - worker_started_ms) >= 5000U) {
            dhcp_pending_logged[i] = true;
            LOG_WARNF("net", "DHCP address still unset after polling", i);
        }
    }
    if (!worker_counters_logged && worker_started_logged &&
        (uint32_t)(sys_now() - worker_started_ms) >= 5000U)
        log_worker_counters();
#if NPK_NET_BOOT_SELFTEST
    if (ping_selftest_started && !ping_selftest_done && !ping_waiting) {
        int result = netstack_ping_once(ping_selftest_target, 300U);
        if (result != -NETSTACK_EAGAIN) {
            ping_selftest_done = true;
            if (result == 0) {
                ping_selftest_succeeded = true;
                log_message(LOG_INFO, "net", "gateway ARP+ICMP echo succeeded");
            }
            else if (result == -NETSTACK_EHOSTUNREACH)
                log_message(LOG_WARN, "net", "gateway ARP unresolved");
            else if (result == -NETSTACK_ETIMEDOUT)
                log_message(LOG_WARN, "net", "gateway ICMP echo timed out");
            else LOG_WARNF("net", "gateway ARP+ICMP echo failed errno", (uint64_t)(uint32_t)-result);
        }
    }
    if (ping_selftest_succeeded && !dns_selftest_started && !dns_selftest_done) {
        dns_selftest_started = true;
        if (!dhcp_dns_verified) {
            dns_selftest_done = true;
            log_message(LOG_WARN, "net", "DNS self-test failed: DHCP DNS server mismatch");
        } else {
            uint32_t resolved_ipv4_be = 0;
            int result = netstack_dns_resolve("example.com", &resolved_ipv4_be, 300U);
            dns_selftest_done = true;
            if (result == NETSTACK_DNS_OK) {
                ip4_addr_t resolved_address;
                memcpy(&resolved_address.addr, &resolved_ipv4_be, sizeof(resolved_address.addr));
                char line[96];
                const char *prefix = "dns_success: example.com=";
                size_t length = 0;
                while (*prefix && length < sizeof(line)) line[length++] = *prefix++;
                length = append_ipv4(line, sizeof(line) - 1U, length, &resolved_address);
                if (length != SIZE_MAX && length < sizeof(line)) {
                    line[length] = '\0';
                    log_message(LOG_INFO, "net", line);
                    int http_result = netstack_tcp_http_probe(resolved_ipv4_be, 500U);
                    if (http_result != NETSTACK_TCP_HTTP_OK)
                        LOG_WARNF("net", "TCP HTTP self-test failed errno",
                                  (uint64_t)(uint32_t)-http_result);
                } else {
                    log_message(LOG_WARN, "net", "DNS self-test failed: result formatting");
                }
            } else {
                LOG_WARNF("net", "DNS self-test failed errno", (uint64_t)(uint32_t)-result);
            }
        }
    }
#endif
}

bool netstack_ready(void) { return initialized; }

static bool status_text(char *buffer, size_t capacity, size_t *length,
                        const char *text) {
    size_t count = strlen(text);
    if (*length > capacity || count > capacity - *length) return false;
    memcpy(buffer + *length, text, count);
    *length += count;
    return true;
}

static bool status_decimal(char *buffer, size_t capacity, size_t *length,
                          uint64_t value) {
    char reverse[20];
    size_t count = 0;
    do {
        reverse[count++] = (char)('0' + value % 10U);
        value /= 10U;
    } while (value && count < sizeof(reverse));
    if (*length > capacity || count > capacity - *length) return false;
    while (count) buffer[(*length)++] = reverse[--count];
    return true;
}

static bool status_hex_byte(char *buffer, size_t capacity, size_t *length,
                            uint8_t value) {
    static const char digits[] = "0123456789abcdef";
    if (*length > capacity || 2U > capacity - *length) return false;
    buffer[(*length)++] = digits[value >> 4];
    buffer[(*length)++] = digits[value & 0xfU];
    return true;
}

static ssize_t netstack_status_build(char *buffer, size_t capacity) {
    if (!buffer || !capacity) return -14;
    size_t length = 0;
    if (!status_text(buffer, capacity, &length,
                     initialized ? "lwIP: active\n" : "lwIP: inactive\n") ||
        !status_text(buffer, capacity, &length, "Ethernet interfaces: ") ||
        !status_decimal(buffer, capacity, &length, netdev_count()) ||
        !status_text(buffer, capacity, &length, "\n")) return -28;

    for (size_t i = 0; i < netdev_count(); ++i) {
        npk_netdev_t *device = netdev_at(i);
        if (!device) continue;
        if (!status_text(buffer, capacity, &length, device->name ? device->name : "net") ||
            !status_text(buffer, capacity, &length, device->link_up ? " link=up mac=" : " link=down mac=")) return -28;
        for (size_t byte = 0; byte < sizeof(device->mac); ++byte) {
            if ((byte && !status_text(buffer, capacity, &length, ":")) ||
                !status_hex_byte(buffer, capacity, &length, device->mac[byte])) return -28;
        }
        if (!status_text(buffer, capacity, &length, " mtu=") ||
            !status_decimal(buffer, capacity, &length, device->mtu) ||
            !status_text(buffer, capacity, &length, " rx=") ||
            !status_decimal(buffer, capacity, &length, device->rx_packets) ||
            !status_text(buffer, capacity, &length, " tx=") ||
            !status_decimal(buffer, capacity, &length, device->tx_packets) ||
            !status_text(buffer, capacity, &length, " tx_busy=") ||
            !status_decimal(buffer, capacity, &length, device->tx_busy) ||
            !status_text(buffer, capacity, &length, " tx_err=") ||
            !status_decimal(buffer, capacity, &length, device->tx_errors) ||
            !status_text(buffer, capacity, &length, " link_down_tx=") ||
            !status_decimal(buffer, capacity, &length, device->tx_link_down) ||
            !status_text(buffer, capacity, &length, " drop=") ||
            !status_decimal(buffer, capacity, &length, device->rx_dropped + device->tx_dropped) ||
            !status_text(buffer, capacity, &length, "\n")) return -28;

        struct netif *interface = interface_for_device(device);
        if (!interface) continue;
        const ip4_addr_t *address = netif_ip4_addr(interface);
        if (!status_text(buffer, capacity, &length, "  IPv4=")) return -28;
        if (ip4_addr_isany_val(*address)) {
            if (!status_text(buffer, capacity, &length, "0.0.0.0 (DHCP pending)\n")) return -28;
        } else {
            const uint8_t *octets = (const uint8_t *)&address->addr;
            for (size_t octet = 0; octet < 4U; ++octet) {
                if ((octet && !status_text(buffer, capacity, &length, ".")) ||
                    !status_decimal(buffer, capacity, &length, octets[octet])) return -28;
            }
            if (!status_text(buffer, capacity, &length, " (DHCP bound) mask=")) return -28;
            const uint8_t *mask_octets = (const uint8_t *)&netif_ip4_netmask(interface)->addr;
            for (size_t octet = 0; octet < 4U; ++octet) {
                if ((octet && !status_text(buffer, capacity, &length, ".")) ||
                    !status_decimal(buffer, capacity, &length, mask_octets[octet])) return -28;
            }
            if (!status_text(buffer, capacity, &length, " gw=")) return -28;
            const uint8_t *gateway_octets = (const uint8_t *)&netif_ip4_gw(interface)->addr;
            for (size_t octet = 0; octet < 4U; ++octet) {
                if ((octet && !status_text(buffer, capacity, &length, ".")) ||
                    !status_decimal(buffer, capacity, &length, gateway_octets[octet])) return -28;
            }
            if (!status_text(buffer, capacity, &length, "\n")) return -28;
        }
    }
    return (ssize_t)length;
}

ssize_t netstack_status_snapshot(char *buffer, size_t capacity) {
    netstack_lock();
    ssize_t result = netstack_status_build(buffer, capacity);
    netstack_unlock();
    return result;
}

static void network_worker(void *argument) {
    (void)argument;
    ++worker_entry_count;
    if (worker_entry_count <= 4U)
        LOG_INFOF("net", "network worker bootstrap entry", worker_entry_count);
    if (!worker_started_logged) {
        worker_started_logged = true;
        worker_started_ms = sys_now();
        log_message(LOG_INFO, "net", "network worker entered scheduler");
    }
    for (;;) {
        ++worker_cycle_count;
        worker_last_stage = 1;
        if (worker_cycle_count <= 2U)
            LOG_INFOF("net", "worker stage cycle begin", worker_cycle_count);
        netstack_lock();
        netdev_poll_all();
        worker_last_stage = 2;
        if (worker_cycle_count <= 2U)
            LOG_INFOF("net", "worker stage netdev poll returned", worker_cycle_count);
        netstack_poll();
        npk_socket_worker_poll();
        worker_last_stage = 3;
        if (worker_cycle_count <= 2U)
            LOG_INFOF("net", "worker stage lwIP poll returned", worker_cycle_count);
        netstack_unlock();
        if (worker_cycle_count <= 2U)
            LOG_INFOF("net", "worker stage before timer sleep", worker_cycle_count);
        timer_sleep_ticks(1U);
        worker_last_stage = 4;
        if (worker_cycle_count <= 2U)
            LOG_INFOF("net", "worker stage timer sleep returned", worker_cycle_count);
        if (worker_cycle_count <= 2U)
            LOG_INFOF("net", "worker stage before scheduler yield", worker_cycle_count);
        scheduler_yield();
        worker_last_stage = 5;
        if (worker_cycle_count <= 2U)
            LOG_INFOF("net", "worker stage yield resumed", worker_cycle_count);
        uint32_t now = sys_now();
        if (worker_heartbeat_count < 4U &&
            (uint32_t)(now - worker_started_ms) >= (worker_heartbeat_count + 1U) * 5000U) {
            ++worker_heartbeat_count;
            LOG_INFOF("net", "worker heartbeat cycles", worker_cycle_count);
            LOG_INFOF("net", "worker heartbeat last stage", worker_last_stage);
        }
    }
}

bool netstack_start_worker(void) {
    if (!netstack_init()) return false;
    if (!scheduler_create_kernel_thread(network_worker, NULL)) {
        LOG_WARNF("net", "could not create network worker", 0);
        return false;
    }
    LOG_INFOF("net", "network worker scheduled", netdev_count());
    return true;
}
