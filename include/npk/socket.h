#ifndef NPK_SOCKET_H
#define NPK_SOCKET_H

#include "types.h"

#define NPK_AF_UNSPEC 0
#define NPK_AF_INET 2
#define NPK_SOCK_STREAM 1
#define NPK_SOCK_DGRAM 2
#define NPK_SOCK_NONBLOCK 0x800
#define NPK_SOCK_CLOEXEC 0x80000
#define NPK_IPPROTO_IP 0
#define NPK_IPPROTO_TCP 6
#define NPK_IPPROTO_UDP 17
#define NPK_SOL_SOCKET 1
#define NPK_SO_ERROR 4
#define NPK_SO_TYPE 3
#define NPK_SOCKADDR_IN_SIZE 16U
#define NPK_SOCKET_MAX 16U
#define NPK_SOCKET_RING_SIZE 4096U

typedef struct __attribute__((packed)) {
    uint16_t family;
    uint16_t port_be;
    uint32_t address_be;
    uint8_t zero[8];
} npk_sockaddr_in_t;

/* All lwIP callbacks and PCB operations run only from npk_socket_worker_poll(),
 * called by the single netstack worker. These entry points only queue bounded
 * state changes or consume/publish ring-buffer bytes. */
int npk_socket_create(int type, int protocol, bool nonblock);
int npk_socket_connect(int slot, uint32_t address_be, uint16_t port_be);
ssize_t npk_socket_send(int slot, const void *data, size_t length,
                        bool has_destination, uint32_t address_be, uint16_t port_be);
ssize_t npk_socket_receive(int slot, void *data, size_t length, bool nonblock,
                           uint32_t *address_be, uint16_t *port_be);
int npk_socket_close(int slot);
uint32_t npk_socket_poll(int slot, uint32_t requested, bool writable);
void npk_socket_worker_poll(void);

#endif
