#ifndef NPK_NETSTACK_H
#define NPK_NETSTACK_H

#include "types.h"

#include <npk/netdev.h>

bool netstack_init(void);
bool netstack_start_worker(void);
void netstack_poll(void);
bool netstack_ready(void);
ssize_t netstack_status_snapshot(char *buffer, size_t capacity);
/* Call from the network worker; returns -EAGAIN while the bounded echo is pending. */
int netstack_ping_once(const uint8_t destination[4], uint64_t timeout_ticks);

enum {
    NETSTACK_DNS_OK = 0,
    NETSTACK_DNS_ERR_INVALID = -22,
    NETSTACK_DNS_ERR_BUSY = -16,
    NETSTACK_DNS_ERR_LINK_DOWN = -100,
    NETSTACK_DNS_ERR_NO_SERVER = -101,
    NETSTACK_DNS_ERR_LOOKUP = -102,
    NETSTACK_DNS_ERR_TIMEOUT = -110
};

/*
 * Call only from the sole network worker. Performs a bounded lwIP DNS lookup;
 * timeout is capped at 300 ticks. Success writes the four IPv4 bytes in
 * network byte order to out_ipv4_be. The distinct negative results above
 * identify invalid input, link-down, missing server, lookup failure, timeout,
 * and an already outstanding DNS request.
 */
int netstack_dns_resolve(const char *hostname, uint32_t *out_ipv4_be,
                         uint32_t timeout_ticks);

enum {
    NETSTACK_TCP_HTTP_OK = 0,
    NETSTACK_TCP_HTTP_ERR_INVALID = -22,
    NETSTACK_TCP_HTTP_ERR_BUSY = -16,
    NETSTACK_TCP_HTTP_ERR_LINK_DOWN = -100,
    NETSTACK_TCP_HTTP_ERR_CONNECTION = -101,
    NETSTACK_TCP_HTTP_ERR_RESET = -102,
    NETSTACK_TCP_HTTP_ERR_RESPONSE = -103,
    NETSTACK_TCP_HTTP_ERR_TIMEOUT = -110,
    NETSTACK_TCP_HTTP_ERR_MEMORY = -12
};

/*
 * Call only from the sole network worker. Connects to IPv4 port 80 and sends
 * a fixed bounded GET / HTTP/1.0 request for example.com. Receive storage is
 * capped at 1024 bytes and timeout at 1000 ticks. tcp_close is attempted on
 * every live PCB; distinct results report link-down, connect failure, RST,
 * invalid HTTP response, timeout, and allocation failure.
 */
int netstack_tcp_http_probe(uint32_t destination_ipv4_be,
                            uint32_t timeout_ticks);

#endif
