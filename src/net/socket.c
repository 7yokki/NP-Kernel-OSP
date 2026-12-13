#include <npk/socket.h>
#include <npk/process.h>
#include <npk/timer.h>
#include <npk/string.h>
#include <npk/vfs.h>
#include <lwip/err.h>
#include <lwip/ip4_addr.h>
#include <lwip/pbuf.h>
#include <lwip/tcp.h>
#include <lwip/udp.h>

#define TCP_CHUNK 1024U
#define UDP_MAX_DATAGRAM 1400U

typedef struct {
    bool used;
    bool nonblock;
    bool connecting;
    bool connected;
    bool connect_pending;
    bool eof;
    bool closing;
    bool udp_ready;
    uint8_t type;
    int error;
    struct tcp_pcb *tcp;
    struct udp_pcb *udp;
    uint32_t peer_address_be;
    uint16_t peer_port_be;
    uint8_t rx[NPK_SOCKET_RING_SIZE];
    uint8_t tx[NPK_SOCKET_RING_SIZE];
    size_t rx_head, rx_tail, rx_count;
    size_t tx_head, tx_tail, tx_count;
    uint8_t udp_tx[UDP_MAX_DATAGRAM];
    size_t udp_tx_length;
    uint32_t udp_tx_address_be;
    uint16_t udp_tx_port_be;
    uint32_t udp_rx_address_be;
    uint16_t udp_rx_port_be;
} socket_slot_t;

static socket_slot_t sockets[NPK_SOCKET_MAX];
static volatile uint32_t sockets_lock;

static void socket_lock(void) {
    while (__sync_lock_test_and_set(&sockets_lock, 1U))
        while (sockets_lock) __asm__ volatile("pause");
}
static void socket_unlock(void) { __sync_lock_release(&sockets_lock); }

static bool valid_slot(int slot) {
    return slot >= 0 && (unsigned)slot < NPK_SOCKET_MAX && sockets[slot].used;
}

static void ring_push(socket_slot_t *s, const uint8_t *data, size_t length) {
    size_t free_bytes = NPK_SOCKET_RING_SIZE - s->rx_count;
    if (length > free_bytes) length = free_bytes;
    for (size_t i = 0; i < length; ++i) {
        s->rx[s->rx_tail] = data[i];
        s->rx_tail = (s->rx_tail + 1U) % NPK_SOCKET_RING_SIZE;
    }
    s->rx_count += length;
}

static size_t ring_pop(uint8_t *ring, size_t *head, size_t *count,
                       uint8_t *out, size_t length) {
    if (length > *count) length = *count;
    for (size_t i = 0; i < length; ++i) {
        out[i] = ring[*head];
        *head = (*head + 1U) % NPK_SOCKET_RING_SIZE;
    }
    *count -= length;
    return length;
}

static err_t tcp_connected_callback(void *argument, struct tcp_pcb *pcb, err_t error) {
    socket_slot_t *s = (socket_slot_t *)argument;
    socket_lock();
    if (s->used && s->tcp == pcb) {
        if (error == ERR_OK) {
            s->connecting = false;
            s->connected = true;
        } else {
            s->connecting = false;
            s->error = error == ERR_RST ? 104 : 111;
        }
    }
    socket_unlock();
    return ERR_OK;
}

static err_t tcp_receive_callback(void *argument, struct tcp_pcb *pcb,
                                  struct pbuf *packet, err_t error) {
    socket_slot_t *s = (socket_slot_t *)argument;
    if (error != ERR_OK) {
        if (packet) pbuf_free(packet);
        socket_lock();
        if (s->used && s->tcp == pcb) s->error = error == ERR_RST ? 104 : 111;
        socket_unlock();
        return ERR_OK;
    }
    if (!packet) {
        socket_lock();
        if (s->used && s->tcp == pcb) s->eof = true;
        socket_unlock();
        return ERR_OK;
    }
    uint8_t chunk[TCP_CHUNK];
    u16_t offset = 0;
    while (offset < packet->tot_len) {
        u16_t amount = (u16_t)(packet->tot_len - offset);
        if (amount > sizeof(chunk)) amount = sizeof(chunk);
        u16_t copied = pbuf_copy_partial(packet, chunk, amount, offset);
        if (copied == 0) break;
        socket_lock();
        if (s->used && s->tcp == pcb) ring_push(s, chunk, copied);
        socket_unlock();
        offset = (u16_t)(offset + copied);
    }
    tcp_recved(pcb, packet->tot_len);
    pbuf_free(packet);
    return ERR_OK;
}

static void tcp_error_callback(void *argument, err_t error) {
    socket_slot_t *s = (socket_slot_t *)argument;
    socket_lock();
    if (s->used) {
        s->tcp = NULL;
        s->connected = false;
        s->connecting = false;
        s->error = error == ERR_RST ? 104 : 111;
    }
    socket_unlock();
}

static void udp_receive_callback(void *argument, struct udp_pcb *pcb,
                                 struct pbuf *packet, const ip_addr_t *address,
                                 u16_t port) {
    socket_slot_t *s = (socket_slot_t *)argument;
    if (!packet) return;
    uint8_t chunk[TCP_CHUNK];
    u16_t offset = 0;
    socket_lock();
    if (s->used && s->udp == pcb) {
        s->udp_rx_address_be = ip4_addr_get_u32(ip_2_ip4(address));
        s->udp_rx_port_be = lwip_htons(port);
    }
    socket_unlock();
    while (offset < packet->tot_len) {
        u16_t amount = (u16_t)(packet->tot_len - offset);
        if (amount > sizeof(chunk)) amount = sizeof(chunk);
        u16_t copied = pbuf_copy_partial(packet, chunk, amount, offset);
        if (!copied) break;
        socket_lock();
        if (s->used && s->udp == pcb) ring_push(s, chunk, copied);
        socket_unlock();
        offset = (u16_t)(offset + copied);
    }
    pbuf_free(packet);
}

int npk_socket_create(int type, int protocol, bool nonblock) {
    if (type != NPK_SOCK_STREAM && type != NPK_SOCK_DGRAM) return -93;
    if (protocol != 0 && !((type == NPK_SOCK_STREAM && protocol == NPK_IPPROTO_TCP) ||
                           (type == NPK_SOCK_DGRAM && protocol == NPK_IPPROTO_UDP))) return -93;
    socket_lock();
    for (unsigned i = 0; i < NPK_SOCKET_MAX; ++i) {
        if (!sockets[i].used) {
            memset(&sockets[i], 0, sizeof(sockets[i]));
            sockets[i].used = true;
            sockets[i].nonblock = nonblock;
            sockets[i].type = (uint8_t)type;
            socket_unlock();
            return (int)i;
        }
    }
    socket_unlock();
    return -24;
}

int npk_socket_connect(int slot, uint32_t address_be, uint16_t port_be) {
    socket_lock();
    if (!valid_slot(slot)) { socket_unlock(); return -9; }
    socket_slot_t *s = &sockets[slot];
    if (s->type == NPK_SOCK_DGRAM) {
        s->peer_address_be = address_be;
        s->peer_port_be = port_be;
        s->connect_pending = true;
        socket_unlock();
        return 0;
    }
    if (s->connected || s->connecting || s->connect_pending) { socket_unlock(); return -106; }
    s->peer_address_be = address_be;
    s->peer_port_be = port_be;
    s->connecting = true;
    s->connect_pending = true;
    bool nonblock = s->nonblock;
    socket_unlock();
    if (nonblock) return -115;
    for (;;) {
        socket_lock();
        bool connected = s->connected;
        bool waiting = s->connecting || s->connect_pending;
        int error = s->error;
        socket_unlock();
        if (connected) return 0;
        if (!waiting) return error ? -error : -111;
        timer_sleep_ticks(1U);
        scheduler_yield();
    }
}

ssize_t npk_socket_send(int slot, const void *data, size_t length,
                        bool has_destination, uint32_t address_be, uint16_t port_be) {
    if (!data && length) return -14;
    if (!length) return 0;
    socket_lock();
    if (!valid_slot(slot)) { socket_unlock(); return -9; }
    socket_slot_t *s = &sockets[slot];
    if (s->error) { int error = s->error; socket_unlock(); return -error; }
    if (s->type == NPK_SOCK_DGRAM) {
        if (s->udp_tx_length) { socket_unlock(); return -11; }
        if (!has_destination) {
            if (!s->peer_port_be) { socket_unlock(); return -107; }
            address_be = s->peer_address_be;
            port_be = s->peer_port_be;
        }
        if (length > sizeof(s->udp_tx)) { socket_unlock(); return -90; }
        memcpy(s->udp_tx, data, length);
        s->udp_tx_length = length;
        s->udp_tx_address_be = address_be;
        s->udp_tx_port_be = port_be;
        socket_unlock();
        return (ssize_t)length;
    }
    if (!s->connected) { socket_unlock(); return s->connecting ? -11 : -107; }
    size_t free_bytes = NPK_SOCKET_RING_SIZE - s->tx_count;
    size_t amount = length < free_bytes ? length : free_bytes;
    for (size_t i = 0; i < amount; ++i) {
        s->tx[s->tx_tail] = ((const uint8_t *)data)[i];
        s->tx_tail = (s->tx_tail + 1U) % NPK_SOCKET_RING_SIZE;
    }
    s->tx_count += amount;
    socket_unlock();
    return amount ? (ssize_t)amount : -11;
}

ssize_t npk_socket_receive(int slot, void *data, size_t length, bool nonblock,
                           uint32_t *address_be, uint16_t *port_be) {
    if (!data && length) return -14;
    if (!length) return 0;
    for (;;) {
        socket_lock();
        if (!valid_slot(slot)) { socket_unlock(); return -9; }
        socket_slot_t *s = &sockets[slot];
        if (s->error && s->rx_count == 0) { int error = s->error; socket_unlock(); return -error; }
        if (s->rx_count) {
            size_t amount = ring_pop(s->rx, &s->rx_head, &s->rx_count, data, length);
            if (address_be) *address_be = s->udp_rx_address_be;
            if (port_be) *port_be = s->udp_rx_port_be;
            socket_unlock();
            return (ssize_t)amount;
        }
        if (s->eof || s->closing) { socket_unlock(); return 0; }
        bool is_nonblock = nonblock || s->nonblock;
        socket_unlock();
        if (is_nonblock) return -11;
        timer_sleep_ticks(1U);
        scheduler_yield();
    }
}

int npk_socket_close(int slot) {
    socket_lock();
    if (!valid_slot(slot)) { socket_unlock(); return -9; }
    sockets[slot].closing = true;
    socket_unlock();
    return 0;
}

uint32_t npk_socket_poll(int slot, uint32_t requested, bool writable) {
    socket_lock();
    if (!valid_slot(slot)) { socket_unlock(); return NPK_VFS_POLLERR; }
    socket_slot_t *s = &sockets[slot];
    uint32_t ready = 0;
    if ((requested & NPK_VFS_POLLIN) && (s->rx_count || s->eof)) ready |= NPK_VFS_POLLIN;
    if (s->error) ready |= NPK_VFS_POLLERR;
    if (writable && (requested & NPK_VFS_POLLOUT) &&
        (s->type == NPK_SOCK_DGRAM ? s->udp_tx_length == 0 : s->connected && s->tx_count < NPK_SOCKET_RING_SIZE))
        ready |= NPK_VFS_POLLOUT;
    if (s->closing && !s->tcp && !s->udp) ready |= NPK_VFS_POLLHUP;
    socket_unlock();
    return ready;
}

static void close_tcp(socket_slot_t *s, struct tcp_pcb *pcb) {
    tcp_arg(pcb, NULL);
    tcp_recv(pcb, NULL);
    tcp_err(pcb, NULL);
    tcp_sent(pcb, NULL);
    err_t result = tcp_close(pcb);
    if (result != ERR_OK) tcp_abort(pcb);
    socket_lock();
    if (s->used && s->tcp == pcb) s->tcp = NULL;
    socket_unlock();
}

void npk_socket_worker_poll(void) {
    for (unsigned i = 0; i < NPK_SOCKET_MAX; ++i) {
        socket_slot_t *s = &sockets[i];
        socket_lock();
        if (!s->used) { socket_unlock(); continue; }
        bool closing = s->closing;
        bool is_udp = s->type == NPK_SOCK_DGRAM;
        bool create_connect = s->connect_pending && !s->tcp && !is_udp;
        bool create_udp = is_udp && (s->connect_pending || s->udp_tx_length) && !s->udp;
        uint32_t peer_ip = s->peer_address_be;
        uint16_t peer_port = s->peer_port_be;
        socket_unlock();

        if (closing) {
            socket_lock();
            struct tcp_pcb *tcp = s->tcp;
            struct udp_pcb *udp = s->udp;
            socket_unlock();
            if (tcp) close_tcp(s, tcp);
            if (udp) { udp_recv(udp, NULL, NULL); udp_remove(udp); socket_lock(); s->udp = NULL; socket_unlock(); }
            socket_lock();
            if (s->used && !s->tcp && !s->udp) memset(s, 0, sizeof(*s));
            socket_unlock();
            continue;
        }
        if (create_connect) {
            struct tcp_pcb *pcb = tcp_new();
            if (!pcb) {
                socket_lock(); s->error = 12; s->connecting = false; s->connect_pending = false; socket_unlock();
                continue;
            }
            socket_lock();
            if (!s->used || s->closing) { socket_unlock(); tcp_abort(pcb); continue; }
            s->tcp = pcb;
            s->connect_pending = false;
            socket_unlock();
            tcp_arg(pcb, s);
            tcp_recv(pcb, tcp_receive_callback);
            tcp_err(pcb, tcp_error_callback);
            tcp_nagle_disable(pcb);
            ip4_addr_t remote;
            ip4_addr_set_u32(&remote, peer_ip);
            err_t result = tcp_connect(pcb, &remote, lwip_ntohs(peer_port), tcp_connected_callback);
            if (result != ERR_OK) {
                tcp_abort(pcb);
                socket_lock(); s->tcp = NULL; s->connecting = false; s->error = 111; socket_unlock();
            }
            continue;
        }
        if (create_udp) {
            struct udp_pcb *pcb = udp_new();
            if (!pcb) { socket_lock(); s->error = 12; s->connect_pending = false; socket_unlock(); continue; }
            udp_recv(pcb, udp_receive_callback, s);
            socket_lock();
            if (!s->used || s->closing) { socket_unlock(); udp_remove(pcb); continue; }
            s->udp = pcb;
            s->udp_ready = true;
            s->connect_pending = false;
            socket_unlock();
        }
        if (is_udp) {
            socket_lock();
            struct udp_pcb *pcb = s->udp;
            size_t amount = s->udp_tx_length;
            uint32_t destination = s->udp_tx_address_be;
            uint16_t destination_port = s->udp_tx_port_be;
            uint8_t packet[UDP_MAX_DATAGRAM];
            if (amount) memcpy(packet, s->udp_tx, amount);
            socket_unlock();
            if (pcb && amount) {
                struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, (u16_t)amount, PBUF_RAM);
                err_t result = ERR_MEM;
                if (p) {
                    memcpy(p->payload, packet, amount);
                    ip4_addr_t remote;
                    ip4_addr_set_u32(&remote, destination);
                    result = udp_sendto(pcb, p, (const ip_addr_t *)&remote, lwip_ntohs(destination_port));
                    pbuf_free(p);
                }
                if (result == ERR_OK) { socket_lock(); s->udp_tx_length = 0; socket_unlock(); }
                else if (result != ERR_MEM) { socket_lock(); s->error = 101; s->udp_tx_length = 0; socket_unlock(); }
            }
            continue;
        }
        socket_lock();
        struct tcp_pcb *pcb = s->tcp;
        size_t amount = s->tx_count;
        if (amount > TCP_CHUNK) amount = TCP_CHUNK;
        uint8_t packet[TCP_CHUNK];
        size_t head = s->tx_head;
        for (size_t j = 0; j < amount; ++j) packet[j] = s->tx[(head + j) % NPK_SOCKET_RING_SIZE];
        socket_unlock();
        if (pcb && amount) {
            err_t result = tcp_write(pcb, packet, (u16_t)amount, TCP_WRITE_FLAG_COPY);
            if (result == ERR_OK) {
                socket_lock();
                if (s->used && s->tcp == pcb) {
                    s->tx_head = (s->tx_head + amount) % NPK_SOCKET_RING_SIZE;
                    s->tx_count -= amount;
                }
                socket_unlock();
                (void)tcp_output(pcb);
            } else if (result != ERR_MEM) {
                socket_lock(); if (s->used) s->error = 104; socket_unlock();
            }
        }
    }
}
