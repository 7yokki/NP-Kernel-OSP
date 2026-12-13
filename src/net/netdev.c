#include <npk/netdev.h>

#define NETDEV_EINVAL 22
#define NETDEV_ENOSPC 28
#define NETDEV_ENODEV 19
#define NETDEV_EMSGSIZE 90
#define NETDEV_EAGAIN 11
#define NETDEV_ENETDOWN 100

static npk_netdev_t *devices[NPK_NETDEV_MAX];
static size_t device_count;
static npk_netdev_rx_fn receive_handler;
static void *receive_context;

void netdev_init(void) {
    for (size_t i = 0; i < NPK_NETDEV_MAX; ++i) devices[i] = NULL;
    device_count = 0;
    receive_handler = NULL;
    receive_context = NULL;
}

bool netdev_register(npk_netdev_t *device) {
    if (!device || !device->name || !device->transmit || device->mtu == 0 ||
        device->mtu > NPK_NETDEV_MTU) return false;
    for (size_t i = 0; i < device_count; ++i)
        if (devices[i] == device) return true;
    if (device_count >= NPK_NETDEV_MAX) return false;
    device->active = true;
    device->rx_packets = 0;
    device->tx_packets = 0;
    device->rx_dropped = 0;
    device->tx_dropped = 0;
    device->tx_link_down = 0;
    device->tx_busy = 0;
    device->tx_errors = 0;
    devices[device_count++] = device;
    return true;
}

size_t netdev_count(void) { return device_count; }

npk_netdev_t *netdev_at(size_t index) {
    return index < device_count ? devices[index] : NULL;
}

void netdev_poll_all(void) {
    for (size_t i = 0; i < device_count; ++i) {
        npk_netdev_t *device = devices[i];
        if (device && device->active && device->poll) device->poll(device);
    }
}

void netdev_set_rx_handler(npk_netdev_rx_fn handler, void *context) {
    receive_handler = handler;
    receive_context = context;
}

void netdev_deliver_rx(npk_netdev_t *device, const uint8_t *frame, size_t length) {
    if (!device || !device->active || !frame || length < 14U ||
        length > NPK_NETDEV_FRAME_MAX) {
        if (device) ++device->rx_dropped;
        return;
    }
    ++device->rx_packets;
    if (!receive_handler) {
        ++device->rx_dropped;
        return;
    }
    receive_handler(device, frame, length, receive_context);
}

int netdev_transmit(npk_netdev_t *device, const uint8_t *frame, size_t length) {
    if (!device || !device->active || !device->transmit) return -NETDEV_ENODEV;
    if (!device->link_up) {
        ++device->tx_link_down;
        ++device->tx_dropped;
        return -NETDEV_ENETDOWN;
    }
    if (!frame || length < 14U) {
        ++device->tx_dropped;
        return -NETDEV_EINVAL;
    }
    if (length > NPK_NETDEV_FRAME_MAX || length > (size_t)device->mtu + 18U) {
        ++device->tx_dropped;
        return -NETDEV_EMSGSIZE;
    }
    int result = device->transmit(device, frame, length);
    if (result == 0) ++device->tx_packets;
    else {
        ++device->tx_dropped;
        if (result == -NETDEV_EAGAIN) ++device->tx_busy;
        else ++device->tx_errors;
    }
    return result;
}
