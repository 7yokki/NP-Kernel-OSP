#ifndef NPK_NETDEV_H
#define NPK_NETDEV_H

#include "types.h"

#define NPK_NETDEV_MAX 8U
#define NPK_NETDEV_NAME_MAX 15U
#define NPK_NETDEV_FRAME_MAX 1518U
#define NPK_NETDEV_MTU 1500U

typedef struct npk_netdev npk_netdev_t;

typedef void (*npk_netdev_poll_fn)(npk_netdev_t *device);
typedef int (*npk_netdev_tx_fn)(npk_netdev_t *device,
                                const uint8_t *frame, size_t length);
typedef void (*npk_netdev_rx_fn)(npk_netdev_t *device,
                                const uint8_t *frame, size_t length,
                                void *context);

struct npk_netdev {
    const char *name;
    uint8_t mac[6];
    uint16_t mtu;
    bool active;
    bool link_up;
    void *driver_data;
    npk_netdev_poll_fn poll;
    npk_netdev_tx_fn transmit;
    uint64_t rx_packets;
    uint64_t tx_packets;
    uint64_t rx_dropped;
    uint64_t tx_dropped;
    uint64_t tx_link_down;
    uint64_t tx_busy;
    uint64_t tx_errors;
};

void netdev_init(void);
bool netdev_register(npk_netdev_t *device);
size_t netdev_count(void);
npk_netdev_t *netdev_at(size_t index);
void netdev_poll_all(void);
void netdev_set_rx_handler(npk_netdev_rx_fn handler, void *context);
void netdev_deliver_rx(npk_netdev_t *device, const uint8_t *frame, size_t length);
int netdev_transmit(npk_netdev_t *device, const uint8_t *frame, size_t length);

#endif
