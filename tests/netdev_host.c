#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <npk/netdev.h>

static unsigned tx_calls;
static unsigned rx_calls;
static size_t last_rx_length;
static int fake_result;
static unsigned checks;

#define CHECK(expression) do { ++checks; assert(expression); } while (0)

static int fake_transmit(npk_netdev_t *device, const uint8_t *frame, size_t length) {
    (void)device;
    CHECK(frame != NULL);
    CHECK(length >= 14U);
    ++tx_calls;
    return fake_result;
}

static void fake_receive(npk_netdev_t *device, const uint8_t *frame,
                         size_t length, void *context) {
    CHECK(device != NULL);
    CHECK(frame != NULL);
    CHECK(context == &rx_calls);
    ++rx_calls;
    last_rx_length = length;
}

int main(void) {
    uint8_t frame[NPK_NETDEV_FRAME_MAX + 1U] = {0};
    npk_netdev_t devices[NPK_NETDEV_MAX] = {0};
    netdev_init();
    CHECK(netdev_count() == 0U);

    for (size_t i = 0; i < NPK_NETDEV_MAX; ++i) {
        devices[i].name = "test";
        devices[i].mtu = NPK_NETDEV_MTU;
        devices[i].transmit = fake_transmit;
        devices[i].link_up = true;
    }
    CHECK(netdev_register(&devices[0]));
    CHECK(netdev_at(0) == &devices[0]);
    CHECK(netdev_at(1) == NULL);
    CHECK(netdev_register(&devices[0]));
    CHECK(netdev_count() == 1U);
    CHECK(!netdev_register(NULL));

    CHECK(netdev_transmit(&devices[0], frame, 14U) == 0);
    CHECK(devices[0].tx_packets == 1U);
    CHECK(tx_calls == 1U);
    CHECK(netdev_transmit(&devices[0], frame, NPK_NETDEV_FRAME_MAX) == 0);
    CHECK(devices[0].tx_packets == 2U);
    CHECK(netdev_transmit(&devices[0], frame, NPK_NETDEV_FRAME_MAX + 1U) == -90);
    CHECK(devices[0].tx_dropped == 1U);
    CHECK(netdev_transmit(&devices[0], frame, 13U) == -22);
    CHECK(devices[0].tx_dropped == 2U);

    devices[0].link_up = false;
    CHECK(netdev_transmit(&devices[0], frame, 60U) == -100);
    CHECK(devices[0].tx_link_down == 1U);
    CHECK(devices[0].tx_dropped == 3U);
    CHECK(tx_calls == 2U);
    devices[0].link_up = true;

    fake_result = -11;
    CHECK(netdev_transmit(&devices[0], frame, 60U) == -11);
    CHECK(devices[0].tx_busy == 1U);
    CHECK(devices[0].tx_errors == 0U);
    fake_result = -5;
    CHECK(netdev_transmit(&devices[0], frame, 60U) == -5);
    CHECK(devices[0].tx_errors == 1U);
    fake_result = 0;

    netdev_set_rx_handler(fake_receive, &rx_calls);
    netdev_deliver_rx(&devices[0], frame, 14U);
    CHECK(rx_calls == 1U);
    CHECK(last_rx_length == 14U);
    netdev_deliver_rx(&devices[0], frame, NPK_NETDEV_FRAME_MAX);
    CHECK(rx_calls == 2U);
    CHECK(last_rx_length == NPK_NETDEV_FRAME_MAX);
    CHECK(devices[0].rx_packets == 2U);
    netdev_deliver_rx(&devices[0], frame, 13U);
    CHECK(devices[0].rx_dropped == 1U);
    netdev_deliver_rx(&devices[0], frame, NPK_NETDEV_FRAME_MAX + 1U);
    CHECK(devices[0].rx_dropped == 2U);

    netdev_set_rx_handler(NULL, NULL);
    netdev_deliver_rx(&devices[0], frame, 60U);
    CHECK(devices[0].rx_packets == 3U);
    CHECK(devices[0].rx_dropped == 3U);

    for (size_t i = 1U; i < NPK_NETDEV_MAX; ++i)
        CHECK(netdev_register(&devices[i]));
    CHECK(netdev_count() == NPK_NETDEV_MAX);
    CHECK(netdev_at(NPK_NETDEV_MAX - 1U) == &devices[NPK_NETDEV_MAX - 1U]);
    npk_netdev_t overflow = {.name = "overflow", .mtu = NPK_NETDEV_MTU,
                             .transmit = fake_transmit, .link_up = true};
    CHECK(!netdev_register(&overflow));
    CHECK(netdev_count() == NPK_NETDEV_MAX);

    printf("PASS: netdev host checks=%u; registration, 8-device cap, MTU/frame bounds, RX drops, link-down, TX busy/error counters\n", checks);
    return 0;
}
