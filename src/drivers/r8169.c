#include <npk/arch.h>
#include <npk/log.h>
#include <npk/memory.h>
#include <npk/netdev.h>
#include <npk/pci.h>
#include <npk/r8169.h>
#include <npk/string.h>

#define RTL_VENDOR_ID 0x10ecU
#define RTL_DEVICE_8161 0x8161U
#define RTL_DEVICE_8168 0x8168U
#define RTL_DEVICE_8169 0x8169U
#define RTL_CLASS_NETWORK 0x02U
#define RTL_SUBCLASS_ETHERNET 0x00U
#define RTL_TX_CONFIG 0x40U
#define RTL_TX_CONFIG_XID_MASK 0x7cfU
#define RTL_REGISTER_WINDOW_MIN 0x44U
#define RTL_REGISTER_WINDOW_DMA_MIN 0xf0U
#define RTL_REGISTER_WINDOW_MAX 0x10000U
#define RTL_STATUS_MAX_DEVICES 8U
#define RTL_MAX_DEVICES 8U
#define RTL_RX_RING_COUNT 8U
#define RTL_TX_RING_COUNT 8U
#define RTL_RX_BUFFER_SIZE 2048U
#define RTL_TX_BUFFER_SIZE 2048U
#define RTL_POLL_BUDGET 8U
#define RTL_RESET_TIMEOUT 100000U
#define RTL_QUIESCE_TIMEOUT 100000U
#define RTL_STOP_DELAY_SPINS 20000U

#define RTL_REG_MAC0 0x00U
#define RTL_REG_MAR0 0x08U
#define RTL_REG_MAR4 0x0cU
#define RTL_REG_TX_DESC_LOW 0x20U
#define RTL_REG_TX_DESC_HIGH 0x24U
#define RTL_REG_CHIP_CMD 0x37U
#define RTL_REG_TX_POLL 0x38U
#define RTL_REG_TX_CONFIG 0x40U
#define RTL_REG_RX_CONFIG 0x44U
#define RTL_REG_CFG9346 0x50U
#define RTL_REG_CONFIG3 0x54U
#define RTL_REG_RX_MAX_SIZE 0xdaU
#define RTL_REG_CPLUS_CMD 0xe0U
#define RTL_REG_RX_DESC_LOW 0xe4U
#define RTL_REG_RX_DESC_HIGH 0xe8U
#define RTL_REG_MAX_TX_PACKET_SIZE 0xecU

/* Cfg9346 (EEPROM command / config register lock).  Config0-5, the
 * descriptor base registers and RxMaxSize/MaxTxPacketSize are only writable
 * while the unlock pattern is set. */
#define RTL_CFG9346_LOCK 0x00U
#define RTL_CFG9346_UNLOCK 0xc0U
#define RTL_CONFIG3_BEACON_EN 0x01U

/* ChipCmd */
#define RTL_CMD_STOP_REQ 0x80U
#define RTL_CMD_RESET 0x10U
#define RTL_CMD_RX_ENABLE 0x08U
#define RTL_CMD_TX_ENABLE 0x04U

#define RTL_TX_POLL_LOW_PRIORITY 0x40U /* NPQ */
#define RTL_TX_DMA_BURST_UNLIMITED (7U << 8)
#define RTL_TX_IFG_NORMAL (3U << 24)
#define RTL_TX_AUTO_FIFO (1U << 7)
#define RTL_TX_CONFIG_EMPTY (1U << 11)
#define RTL_RX_FIFO_UNLIMITED (7U << 13)
#define RTL_RX_128_INT_EN (1U << 15)
#define RTL_RX_MULTI_EN (1U << 14)
#define RTL_RX_EARLY_OFF (1U << 11)
#define RTL_RX_DMA_BURST_UNLIMITED (7U << 8)
#define RTL_RX_ACCEPT_PHYSICAL 0x02U
#define RTL_RX_ACCEPT_MULTICAST 0x04U
#define RTL_RX_ACCEPT_BROADCAST 0x08U

#define RTL_CPLUS_RX_CHECKSUM (1U << 5)
#define RTL_CPLUS_RX_VLAN (1U << 6)

#define RTL_MAX_TX_PACKET_LEGACY 0x3fU
#define RTL_MAX_TX_PACKET_EARLY 0x27U

/* MAC version numbers follow the Linux r8169 driver (RTL_GIGA_MAC_VER_xx). */
#define RTL_MAC_8168B 17U
#define RTL_MAC_8168C_FIRST 18U
#define RTL_MAC_8168C_LAST 24U
#define RTL_MAC_8168DP_A 28U
#define RTL_MAC_8168DP_B 31U
#define RTL_MAC_8168E_FIRST 32U
#define RTL_MAC_8168EVL 34U
#define RTL_MAC_8411 38U
#define RTL_MAC_8168G 40U

#define RTL_DESC_OWN (1U << 31)
#define RTL_DESC_EOR (1U << 30)
#define RTL_DESC_FIRST  (1U << 29)
#define RTL_DESC_LAST   (1U << 28)
#define RTL_RX_ERROR_SUMMARY (1U << 21)
#define RTL_RX_LENGTH_MASK 0x3fffU
#define RTL_RX_FCS_SIZE 4U

typedef struct NPK_PACKED {
    uint32_t options1;
    uint32_t options2;
    uint64_t buffer;
} r8169_descriptor_t;

typedef struct {
    bool initialized;
    bool io_space;
    uint8_t mac_version;
    uint16_t io_base;
    volatile uint8_t *mmio;
    uint64_t mmio_size;
    uint8_t bus;
    uint8_t slot;
    uint8_t function;
    paddr_t rx_ring_physical;
    paddr_t tx_ring_physical;
    r8169_descriptor_t *rx_ring;
    r8169_descriptor_t *tx_ring;
    paddr_t rx_buffer_physical[RTL_RX_RING_COUNT];
    paddr_t tx_buffer_physical[RTL_TX_RING_COUNT];
    uint16_t rx_index;
    uint16_t tx_producer;
    uint16_t tx_consumer;
    uint16_t tx_pending;
    bool rx_discarding;
    uint8_t rx_frame[NPK_NETDEV_FRAME_MAX];
    npk_netdev_t netdev;
} r8169_device_state_t;

typedef struct {
    uint64_t bdf;
    uint16_t vendor_id;
    uint16_t device_id;
    uint16_t xid;
    uint8_t revision;
    bool xid_valid;
    bool packet_io_ready;
    uint8_t mac[6];
    const char *model;
} r8169_status_record_t;

static r8169_status_record_t status_records[RTL_STATUS_MAX_DEVICES];
static size_t status_record_count;
static size_t status_records_dropped;
static r8169_device_state_t device_states[RTL_MAX_DEVICES];
static size_t device_state_count;
static const char *const rtl_netdev_names[RTL_MAX_DEVICES] = {
    "rtl0", "rtl1", "rtl2", "rtl3", "rtl4", "rtl5", "rtl6", "rtl7"
};

/* XID whitelist for the RTL8168/RTL8111 family, mirroring the Linux r8169
 * classification (XID = TxConfig[30:20], mask 0x7cf applied by the caller).
 * Order matters: the first match wins, so the narrow 0x7cf entries precede
 * the wider 0x7c8 entries of the same group.
 *
 * Deliberately NOT whitelisted:
 *  - RTL8168EP/8111EP (XID 0x500-0x502) and RTL8117 (0x54a): they need DASH /
 *    OCP / CMAC handling before reset that this driver does not implement.
 *  - RTL8168DP early XID 0x288, RTL8168G XID 0x4c1 and RTL8168H XID 0x540:
 *    Linux itself never matches them (never seen in the wild).
 *  - RTL8169/8110 (gigabit PCI-X era) and RTL8125: different start sequence.
 * Chip-specific PHY/EPHY/ERI/ASPM tuning and PHY firmware are not ported;
 * the link comes up with the PHY defaults left by the firmware. */
static const npk_r8169_xid_profile_t xid_profiles[] = {
    /* 8168H family */
    { .mask = 0x7cfU, .value = 0x541U, .mac_version = 46U,
      .model = "RTL8168H/RTL8111H" },
    /* 8168G family */
    { .mask = 0x7cfU, .value = 0x5c8U, .mac_version = 44U,
      .model = "RTL8411B" },
    { .mask = 0x7cfU, .value = 0x509U, .mac_version = 42U,
      .model = "RTL8168GU/RTL8111GU" },
    { .mask = 0x7cfU, .value = 0x4c0U, .mac_version = 40U,
      .model = "RTL8168G/RTL8111G" },
    /* 8168F family */
    { .mask = 0x7c8U, .value = 0x488U, .mac_version = 38U,
      .model = "RTL8411" },
    { .mask = 0x7cfU, .value = 0x481U, .mac_version = 36U,
      .model = "RTL8168F/RTL8111F" },
    { .mask = 0x7cfU, .value = 0x480U, .mac_version = 35U,
      .model = "RTL8168F/RTL8111F" },
    /* 8168E family */
    { .mask = 0x7c8U, .value = 0x2c8U, .mac_version = 34U,
      .model = "RTL8168E-VL/RTL8111E-VL" },
    { .mask = 0x7cfU, .value = 0x2c1U, .mac_version = 32U,
      .model = "RTL8168E/RTL8111E" },
    { .mask = 0x7c8U, .value = 0x2c0U, .mac_version = 33U,
      .model = "RTL8168E/RTL8111E" },
    /* 8168D family */
    { .mask = 0x7cfU, .value = 0x281U, .mac_version = 25U,
      .model = "RTL8168D/RTL8111D" },
    { .mask = 0x7c8U, .value = 0x280U, .mac_version = 26U,
      .model = "RTL8168D/RTL8111D" },
    /* 8168DP family */
    { .mask = 0x7cfU, .value = 0x28aU, .mac_version = 28U,
      .model = "RTL8168DP/RTL8111DP" },
    { .mask = 0x7cfU, .value = 0x28bU, .mac_version = 31U,
      .model = "RTL8168DP/RTL8111DP" },
    /* 8168C family */
    { .mask = 0x7cfU, .value = 0x3c9U, .mac_version = 23U,
      .model = "RTL8168CP/RTL8111CP" },
    { .mask = 0x7cfU, .value = 0x3c8U, .mac_version = 18U,
      .model = "RTL8168CP/RTL8111CP" },
    { .mask = 0x7c8U, .value = 0x3c8U, .mac_version = 24U,
      .model = "RTL8168CP/RTL8111CP" },
    { .mask = 0x7cfU, .value = 0x3c0U, .mac_version = 19U,
      .model = "RTL8168C/RTL8111C" },
    { .mask = 0x7cfU, .value = 0x3c2U, .mac_version = 20U,
      .model = "RTL8168C/RTL8111C" },
    { .mask = 0x7cfU, .value = 0x3c3U, .mac_version = 21U,
      .model = "RTL8168C/RTL8111C" },
    { .mask = 0x7c8U, .value = 0x3c0U, .mac_version = 22U,
      .model = "RTL8168C/RTL8111C" },
    /* 8168B family */
    { .mask = 0x7c8U, .value = 0x380U, .mac_version = 17U,
      .model = "RTL8168B/RTL8111B" }
};

const npk_r8169_xid_profile_t *r8169_classify_xid(uint16_t xid) {
    for (size_t i = 0; i < sizeof(xid_profiles) / sizeof(xid_profiles[0]); ++i) {
        if ((xid & xid_profiles[i].mask) == xid_profiles[i].value)
            return &xid_profiles[i];
    }
    return NULL;
}

_Static_assert(sizeof(r8169_descriptor_t) == 16U, "RTL816x descriptor must be 16 bytes");

static uint8_t rtl_read8(const r8169_device_state_t *state, uint16_t offset) {
    if (state->io_space) return inb((uint16_t)(state->io_base + offset));
    return *(volatile uint8_t *)(state->mmio + offset);
}

/* Built from byte reads so no 16-bit port-input helper is required. */
static uint16_t rtl_read16(const r8169_device_state_t *state, uint16_t offset) {
    return (uint16_t)(rtl_read8(state, offset) |
                      ((uint16_t)rtl_read8(state, (uint16_t)(offset + 1U)) << 8));
}

static uint32_t rtl_read32(const r8169_device_state_t *state, uint16_t offset) {
    if (state->io_space) return inl((uint16_t)(state->io_base + offset));
    return *(volatile uint32_t *)(state->mmio + offset);
}

static void rtl_write8(const r8169_device_state_t *state, uint16_t offset,
                       uint8_t value) {
    if (state->io_space) outb((uint16_t)(state->io_base + offset), value);
    else *(volatile uint8_t *)(state->mmio + offset) = value;
}

static void rtl_write16(const r8169_device_state_t *state, uint16_t offset,
                        uint16_t value) {
    if (state->io_space) outw((uint16_t)(state->io_base + offset), value);
    else *(volatile uint16_t *)(state->mmio + offset) = value;
}

static void rtl_write32(const r8169_device_state_t *state, uint16_t offset,
                        uint32_t value) {
    if (state->io_space) outl((uint16_t)(state->io_base + offset), value);
    else *(volatile uint32_t *)(state->mmio + offset) = value;
}

static void rtl_dma_barrier(void) {
    __asm__ volatile ("mfence" ::: "memory");
}

static void rtl_cpu_relax(void) {
    __asm__ volatile ("pause" ::: "memory");
}

static void rtl_unlock_config(const r8169_device_state_t *state) {
    rtl_write8(state, RTL_REG_CFG9346, RTL_CFG9346_UNLOCK);
}

static void rtl_lock_config(const r8169_device_state_t *state) {
    rtl_write8(state, RTL_REG_CFG9346, RTL_CFG9346_LOCK);
}

static bool rtl_bind_register_window(const npk_pci_device_t *device,
                                     r8169_device_state_t *state) {
    if (!device || !state) return false;
    for (uint8_t bar_index = 0; bar_index < 6U; ++bar_index) {
        npk_pci_bar_info_t bar;
        if (!pci_get_bar_info(device, bar_index, &bar) ||
            bar.size < RTL_REGISTER_WINDOW_DMA_MIN ||
            bar.size > RTL_REGISTER_WINDOW_MAX) continue;
        if (bar.is_io) {
            if (bar.base > UINT16_MAX ||
                bar.base > UINT16_MAX - RTL_REG_MAX_TX_PACKET_SIZE) continue;
            state->io_space = true;
            state->io_base = (uint16_t)bar.base;
            return true;
        }
        volatile uint8_t *mapped =
            (volatile uint8_t *)vmm_map_mmio(bar.base, (size_t)bar.size);
        if (!mapped) continue;
        state->io_space = false;
        state->mmio = mapped;
        state->mmio_size = bar.size;
        return true;
    }
    return false;
}

static bool rtl_enable_bus_master(const npk_pci_device_t *device,
                                  const r8169_device_state_t *state) {
    uint32_t command_status = pci_config_read32(device->bus, device->slot,
                                                 device->function, 0x04U);
    if (command_status == UINT32_MAX) return false;
    uint16_t command = (uint16_t)command_status;
    uint16_t required = (uint16_t)(command | 0x04U |
                                   (state->io_space ? 0x01U : 0x02U));
    if (required != command)
        pci_config_write32(device->bus, device->slot, device->function,
                           0x04U, required);
    command_status = pci_config_read32(device->bus, device->slot,
                                       device->function, 0x04U);
    return command_status != UINT32_MAX &&
           (((uint16_t)command_status & 0x04U) != 0);
}

/* Ask the chip to stop DMA and drain its TX FIFO before the software reset,
 * following the per-generation sequence of the Linux driver.  Timeouts here
 * are not fatal: the reset itself is still attempted afterwards. */
static void rtl_quiesce(const r8169_device_state_t *state) {
    uint8_t version = state->mac_version;
    if (version == RTL_MAC_8168DP_A || version == RTL_MAC_8168DP_B) {
        for (uint32_t attempt = 0; attempt < RTL_QUIESCE_TIMEOUT; ++attempt) {
            if ((rtl_read8(state, RTL_REG_TX_POLL) & RTL_TX_POLL_LOW_PRIORITY) == 0) break;
            rtl_cpu_relax();
        }
        return;
    }
    rtl_write8(state, RTL_REG_CHIP_CMD,
               (uint8_t)(rtl_read8(state, RTL_REG_CHIP_CMD) | RTL_CMD_STOP_REQ));
    if (version >= RTL_MAC_8168EVL) {
        for (uint32_t attempt = 0; attempt < RTL_QUIESCE_TIMEOUT; ++attempt) {
            if (rtl_read32(state, RTL_REG_TX_CONFIG) & RTL_TX_CONFIG_EMPTY) break;
            rtl_cpu_relax();
        }
    } else {
        for (uint32_t spin = 0; spin < RTL_STOP_DELAY_SPINS; ++spin) rtl_cpu_relax();
    }
}

static bool rtl_reset(const r8169_device_state_t *state) {
    if (rtl_read8(state, RTL_REG_CHIP_CMD) == UINT8_MAX) return false;
    rtl_quiesce(state);
    rtl_write8(state, RTL_REG_CHIP_CMD, RTL_CMD_RESET);
    for (uint32_t attempt = 0; attempt < RTL_RESET_TIMEOUT; ++attempt) {
        uint8_t command = rtl_read8(state, RTL_REG_CHIP_CMD);
        if (command == UINT8_MAX) return false;
        if ((command & RTL_CMD_RESET) == 0) return true;
        rtl_cpu_relax();
    }
    return false;
}

static bool rtl_read_mac(const r8169_device_state_t *state, uint8_t mac[6]) {
    bool all_zero = true;
    bool all_ff = true;
    for (size_t i = 0; i < 6U; ++i) {
        mac[i] = rtl_read8(state, (uint16_t)(RTL_REG_MAC0 + i));
        if (mac[i] != 0) all_zero = false;
        if (mac[i] != UINT8_MAX) all_ff = false;
    }
    return !all_zero && !all_ff;
}

static void rtl_free_dma(r8169_device_state_t *state) {
    if (state->rx_ring_physical) pmm_free_page(state->rx_ring_physical);
    if (state->tx_ring_physical) pmm_free_page(state->tx_ring_physical);
    for (size_t i = 0; i < RTL_RX_RING_COUNT; ++i)
        if (state->rx_buffer_physical[i]) pmm_free_page(state->rx_buffer_physical[i]);
    for (size_t i = 0; i < RTL_TX_RING_COUNT; ++i)
        if (state->tx_buffer_physical[i]) pmm_free_page(state->tx_buffer_physical[i]);
    state->rx_ring_physical = 0;
    state->tx_ring_physical = 0;
    for (size_t i = 0; i < RTL_RX_RING_COUNT; ++i) state->rx_buffer_physical[i] = 0;
    for (size_t i = 0; i < RTL_TX_RING_COUNT; ++i) state->tx_buffer_physical[i] = 0;
    state->rx_ring = NULL;
    state->tx_ring = NULL;
}

static bool rtl_alloc_dma(r8169_device_state_t *state) {
    state->rx_ring_physical = pmm_alloc_page();
    state->tx_ring_physical = pmm_alloc_page();
    if (!state->rx_ring_physical || !state->tx_ring_physical) {
        rtl_free_dma(state);
        return false;
    }
    state->rx_ring = (r8169_descriptor_t *)phys_to_virt(state->rx_ring_physical);
    state->tx_ring = (r8169_descriptor_t *)phys_to_virt(state->tx_ring_physical);
    memset(state->rx_ring, 0, NPK_PAGE_SIZE);
    memset(state->tx_ring, 0, NPK_PAGE_SIZE);
    for (size_t i = 0; i < RTL_RX_RING_COUNT; ++i) {
        state->rx_buffer_physical[i] = pmm_alloc_page();
        if (!state->rx_buffer_physical[i]) {
            rtl_free_dma(state);
            return false;
        }
        memset(phys_to_virt(state->rx_buffer_physical[i]), 0, NPK_PAGE_SIZE);
    }
    for (size_t i = 0; i < RTL_TX_RING_COUNT; ++i) {
        state->tx_buffer_physical[i] = pmm_alloc_page();
        if (!state->tx_buffer_physical[i]) {
            rtl_free_dma(state);
            return false;
        }
        memset(phys_to_virt(state->tx_buffer_physical[i]), 0, NPK_PAGE_SIZE);
    }
    return true;
}

static void rtl_init_descriptors(r8169_device_state_t *state) {
    for (size_t i = 0; i < RTL_RX_RING_COUNT; ++i) {
        r8169_descriptor_t *descriptor = &state->rx_ring[i];
        descriptor->options2 = 0;
        descriptor->buffer = state->rx_buffer_physical[i];
        uint32_t eor = i == RTL_RX_RING_COUNT - 1U ? RTL_DESC_EOR : 0;
        descriptor->options1 = eor | RTL_DESC_OWN | RTL_RX_BUFFER_SIZE;
    }
    for (size_t i = 0; i < RTL_TX_RING_COUNT; ++i) {
        r8169_descriptor_t *descriptor = &state->tx_ring[i];
        descriptor->options1 = i == RTL_TX_RING_COUNT - 1U ? RTL_DESC_EOR : 0;
        descriptor->options2 = 0;
        descriptor->buffer = state->tx_buffer_physical[i];
    }
    rtl_dma_barrier();
}

static void rtl_rearm_rx(r8169_device_state_t *state, uint16_t index) {
    r8169_descriptor_t *descriptor = &state->rx_ring[index];
    uint32_t eor = index == RTL_RX_RING_COUNT - 1U ? RTL_DESC_EOR : 0;
    descriptor->options2 = 0;
    rtl_dma_barrier();
    descriptor->options1 = RTL_DESC_OWN | eor | RTL_RX_BUFFER_SIZE;
}

static void rtl_reap_tx(r8169_device_state_t *state) {
    while (state->tx_pending != 0) {
        r8169_descriptor_t *descriptor = &state->tx_ring[state->tx_consumer];
        rtl_dma_barrier();
        uint32_t options = descriptor->options1;
        if (options & RTL_DESC_OWN) break;
        state->tx_consumer = (uint16_t)((state->tx_consumer + 1U) % RTL_TX_RING_COUNT);
        --state->tx_pending;
    }
}

static void rtl_poll_rx(r8169_device_state_t *state) {
    for (uint32_t processed = 0; processed < RTL_POLL_BUDGET; ++processed) {
        uint16_t index = state->rx_index;
        r8169_descriptor_t *descriptor = &state->rx_ring[index];
        rtl_dma_barrier();
        uint32_t options = descriptor->options1;
        if (options & RTL_DESC_OWN) break;

        bool first = (options & RTL_DESC_FIRST) != 0;
        bool last = (options & RTL_DESC_LAST) != 0;
        bool deliver = false;
        size_t frame_length = 0;
        if (state->rx_discarding) {
            if (last) state->rx_discarding = false;
        } else if (!first || !last || (options & RTL_RX_ERROR_SUMMARY)) {
            state->rx_discarding = !last;
        } else {
            uint32_t wire_length = options & RTL_RX_LENGTH_MASK;
            if (wire_length >= RTL_RX_FCS_SIZE &&
                wire_length - RTL_RX_FCS_SIZE <= NPK_NETDEV_FRAME_MAX) {
                frame_length = wire_length - RTL_RX_FCS_SIZE;
                memcpy(state->rx_frame, phys_to_virt(state->rx_buffer_physical[index]),
                       frame_length);
                deliver = frame_length >= 14U;
            }
        }
        rtl_rearm_rx(state, index);
        state->rx_index = (uint16_t)((index + 1U) % RTL_RX_RING_COUNT);
        if (deliver)
            netdev_deliver_rx(&state->netdev, state->rx_frame, frame_length);
    }
}

static void rtl_poll(npk_netdev_t *device) {
    if (!device || !device->driver_data) return;
    r8169_device_state_t *state = (r8169_device_state_t *)device->driver_data;
    if (!state->initialized) return;
    rtl_reap_tx(state);
    rtl_poll_rx(state);
}

static int rtl_transmit(npk_netdev_t *device, const uint8_t *frame, size_t length) {
    if (!device || !device->driver_data || !frame || length < 14U ||
        length > NPK_NETDEV_FRAME_MAX) return -22;
    r8169_device_state_t *state = (r8169_device_state_t *)device->driver_data;
    if (!state->initialized) return -19;
    rtl_reap_tx(state);
    if (state->tx_pending >= RTL_TX_RING_COUNT) return -11;

    size_t wire_length = length < 60U ? 60U : length;
    if (wire_length > RTL_TX_BUFFER_SIZE) return -90;
    uint16_t index = state->tx_producer;
    uint8_t *buffer = (uint8_t *)phys_to_virt(state->tx_buffer_physical[index]);
    memcpy(buffer, frame, length);
    if (wire_length > length) memset(buffer + length, 0, wire_length - length);
    r8169_descriptor_t *descriptor = &state->tx_ring[index];
    uint32_t eor = index == RTL_TX_RING_COUNT - 1U ? RTL_DESC_EOR : 0;
    descriptor->options2 = 0;
    rtl_dma_barrier();
    descriptor->options1 = eor | RTL_DESC_FIRST | RTL_DESC_LAST |
                           RTL_DESC_OWN | (uint32_t)wire_length;
    rtl_dma_barrier();
    state->tx_producer = (uint16_t)((index + 1U) % RTL_TX_RING_COUNT);
    ++state->tx_pending;
    rtl_write8(state, RTL_REG_TX_POLL, RTL_TX_POLL_LOW_PRIORITY);
    return 0;
}

/* TxConfig: AUTO_FIFO is used by RTL8168E-VL and every later whitelisted
 * generation (Linux rtl_is_8168evl_up). */
static uint32_t rtl_tx_config_value(uint8_t version) {
    uint32_t value = RTL_TX_IFG_NORMAL | RTL_TX_DMA_BURST_UNLIMITED;
    if (version >= RTL_MAC_8168EVL) value |= RTL_TX_AUTO_FIFO;
    return value;
}

/* RxConfig per generation, as in Linux rtl_init_rxcfg(). */
static uint32_t rtl_rx_config_value(uint8_t version) {
    uint32_t value;
    if ((version >= RTL_MAC_8168C_FIRST && version <= RTL_MAC_8168C_LAST) ||
        (version >= RTL_MAC_8168EVL && version <= RTL_MAC_8411))
        value = RTL_RX_128_INT_EN | RTL_RX_MULTI_EN | RTL_RX_DMA_BURST_UNLIMITED;
    else if (version >= RTL_MAC_8168G)
        value = RTL_RX_128_INT_EN | RTL_RX_MULTI_EN | RTL_RX_DMA_BURST_UNLIMITED |
                RTL_RX_EARLY_OFF;
    else
        value = RTL_RX_FIFO_UNLIMITED | RTL_RX_DMA_BURST_UNLIMITED;
    return value | RTL_RX_ACCEPT_PHYSICAL | RTL_RX_ACCEPT_MULTICAST |
           RTL_RX_ACCEPT_BROADCAST;
}

/* Hardware start sequence (Linux rtl_hw_start() order):
 *   1. unlock Cfg9346, program descriptor bases / RxMaxSize / C+ command /
 *      Config3 / MaxTxPacketSize, lock Cfg9346 again;
 *   2. set ChipCmd RX|TX enable;
 *   3. only then write TxConfig / RxConfig and the multicast hash.
 * All offloads stay disabled in this raw-frame slice. */
static void rtl_hw_start(r8169_device_state_t *state) {
    uint8_t version = state->mac_version;

    rtl_unlock_config(state);
    rtl_write32(state, RTL_REG_TX_DESC_HIGH, (uint32_t)(state->tx_ring_physical >> 32));
    rtl_write32(state, RTL_REG_TX_DESC_LOW, (uint32_t)state->tx_ring_physical);
    rtl_write32(state, RTL_REG_RX_DESC_HIGH, (uint32_t)(state->rx_ring_physical >> 32));
    rtl_write32(state, RTL_REG_RX_DESC_LOW, (uint32_t)state->rx_ring_physical);
    rtl_write16(state, RTL_REG_RX_MAX_SIZE, (uint16_t)(RTL_RX_BUFFER_SIZE + 1U));

    uint16_t cplus = rtl_read16(state, RTL_REG_CPLUS_CMD);
    if (cplus != UINT16_MAX)
        rtl_write16(state, RTL_REG_CPLUS_CMD,
                    (uint16_t)(cplus & ~(RTL_CPLUS_RX_CHECKSUM | RTL_CPLUS_RX_VLAN)));

    uint8_t config3 = rtl_read8(state, RTL_REG_CONFIG3);
    if (config3 != UINT8_MAX)
        rtl_write8(state, RTL_REG_CONFIG3, (uint8_t)(config3 & ~RTL_CONFIG3_BEACON_EN));
    rtl_write8(state, RTL_REG_MAX_TX_PACKET_SIZE,
               version >= 32U ? RTL_MAX_TX_PACKET_EARLY : RTL_MAX_TX_PACKET_LEGACY);
    rtl_lock_config(state);

    rtl_write8(state, RTL_REG_CHIP_CMD, RTL_CMD_RX_ENABLE | RTL_CMD_TX_ENABLE);
    rtl_write32(state, RTL_REG_TX_CONFIG, rtl_tx_config_value(version));
    rtl_write32(state, RTL_REG_RX_CONFIG, rtl_rx_config_value(version));
    /* AcceptMulticast is only effective with a populated hash filter. */
    rtl_write32(state, RTL_REG_MAR0, UINT32_MAX);
    rtl_write32(state, RTL_REG_MAR4, UINT32_MAX);
}

static bool rtl_init_packet_io(const npk_pci_device_t *device,
                               r8169_device_state_t *state,
                               const npk_r8169_xid_profile_t *profile) {
    memset(state, 0, sizeof(*state));
    if (!profile) return false;
    state->bus = device->bus;
    state->slot = device->slot;
    state->function = device->function;
    state->mac_version = (uint8_t)profile->mac_version;
    if (!rtl_bind_register_window(device, state) ||
        !rtl_enable_bus_master(device, state) || !rtl_reset(state)) return false;

    uint8_t mac[6];
    if (!rtl_read_mac(state, mac) || !rtl_alloc_dma(state)) {
        rtl_free_dma(state);
        return false;
    }
    rtl_init_descriptors(state);
    rtl_hw_start(state);

    state->netdev.name = rtl_netdev_names[device_state_count];
    state->netdev.mtu = NPK_NETDEV_MTU;
    memcpy(state->netdev.mac, mac, sizeof(mac));
    state->netdev.driver_data = state;
    state->netdev.poll = rtl_poll;
    state->netdev.transmit = rtl_transmit;
    if (!netdev_register(&state->netdev)) {
        rtl_write8(state, RTL_REG_CHIP_CMD, 0);
        rtl_free_dma(state);
        return false;
    }
    state->initialized = true;
    return true;
}

static bool status_append_text(char *buffer, size_t capacity, size_t *length,
                               const char *text) {
    size_t count = 0;
    while (text[count]) ++count;
    if (*length > capacity || count > capacity - *length) return false;
    for (size_t i = 0; i < count; ++i) buffer[(*length)++] = text[i];
    return true;
}

static bool status_append_hex(char *buffer, size_t capacity, size_t *length,
                              uint64_t value) {
    static const char digits[] = "0123456789abcdef";
    char reverse[16];
    size_t count = 0;
    do {
        reverse[count++] = digits[value & 0xfU];
        value >>= 4;
    } while (value && count < sizeof(reverse));
    if (*length > capacity || count + 2U > capacity - *length) return false;
    buffer[(*length)++] = '0';
    buffer[(*length)++] = 'x';
    while (count) buffer[(*length)++] = reverse[--count];
    return true;
}

static bool status_append_decimal(char *buffer, size_t capacity, size_t *length,
                                  size_t value) {
    char reverse[3U * sizeof(size_t)];
    size_t count = 0;
    do {
        reverse[count++] = (char)('0' + value % 10U);
        value /= 10U;
    } while (value && count < sizeof(reverse));
    if (*length > capacity || count > capacity - *length) return false;
    while (count) buffer[(*length)++] = reverse[--count];
    return true;
}

static bool status_append_mac(char *buffer, size_t capacity, size_t *length,
                              const uint8_t mac[6]) {
    static const char digits[] = "0123456789abcdef";
    if (*length > capacity || capacity - *length < 17U) return false;
    for (size_t i = 0; i < 6U; ++i) {
        if (i) buffer[(*length)++] = ':';
        buffer[(*length)++] = digits[mac[i] >> 4];
        buffer[(*length)++] = digits[mac[i] & 0xfU];
    }
    return true;
}

static void save_status_record(const npk_pci_device_t *device, uint64_t bdf,
                               bool xid_valid, uint16_t xid,
                               const npk_r8169_xid_profile_t *profile) {
    if (status_record_count >= RTL_STATUS_MAX_DEVICES) {
        ++status_records_dropped;
        return;
    }
    status_records[status_record_count++] = (r8169_status_record_t){
        .bdf = bdf,
        .vendor_id = device->vendor_id,
        .device_id = device->device_id,
        .xid = xid,
        .revision = device->revision,
        .xid_valid = xid_valid,
        .model = profile ? profile->model : NULL
    };
}

ssize_t r8169_status_snapshot(char *buffer, size_t capacity) {
    if (!buffer || capacity == 0) return -14;
    size_t length = 0;
    if (!status_append_text(buffer, capacity, &length,
                            "Realtek RTL816x discovery (whitelisted packet I/O slice)\n")) return -28;
    if (status_record_count == 0) {
        if (!status_append_text(buffer, capacity, &length,
                                "No Realtek 8161/8168/8169 device found\n")) return -28;
    }
    for (size_t i = 0; i < status_record_count; ++i) {
        const r8169_status_record_t *record = &status_records[i];
        bool ok = status_append_text(buffer, capacity, &length, "BDF=") &&
                  status_append_hex(buffer, capacity, &length, record->bdf) &&
                  status_append_text(buffer, capacity, &length, " VID:DID=") &&
                  status_append_hex(buffer, capacity, &length, record->vendor_id) &&
                  status_append_text(buffer, capacity, &length, ":") &&
                  status_append_hex(buffer, capacity, &length, record->device_id) &&
                  status_append_text(buffer, capacity, &length, " revision=") &&
                  status_append_hex(buffer, capacity, &length, record->revision);
        if (!ok) return -28;
        if (!record->xid_valid) {
            if (!status_append_text(buffer, capacity, &length,
                                    " XID unavailable (BAR read failed)\n")) return -28;
            continue;
        }
        if (!status_append_text(buffer, capacity, &length, " XID=") ||
            !status_append_hex(buffer, capacity, &length, record->xid) ||
            !status_append_text(buffer, capacity, &length, " ") ||
            !status_append_text(buffer, capacity, &length,
                                record->model ? record->model : "unsupported XID")) return -28;
        if (record->packet_io_ready) {
            if (!status_append_text(buffer, capacity, &length,
                                    " packet I/O configured (polling) MAC=") ||
                !status_append_mac(buffer, capacity, &length, record->mac) ||
                !status_append_text(buffer, capacity, &length, "\n")) return -28;
        } else if (!status_append_text(buffer, capacity, &length,
                                       " packet I/O unavailable\n")) return -28;
    }
    if (status_records_dropped &&
        (!status_append_text(buffer, capacity, &length, "Additional devices omitted: ") ||
         !status_append_decimal(buffer, capacity, &length, status_records_dropped) ||
         !status_append_text(buffer, capacity, &length, "\n"))) return -28;
    return (ssize_t)length;
}

static bool is_supported_pci_id(const npk_pci_device_t *device) {
    if (!device || device->vendor_id != RTL_VENDOR_ID ||
        device->class_code != RTL_CLASS_NETWORK ||
        device->subclass != RTL_SUBCLASS_ETHERNET) return false;
    return device->device_id == RTL_DEVICE_8161 ||
           device->device_id == RTL_DEVICE_8168 ||
           device->device_id == RTL_DEVICE_8169;
}

static bool read_tx_config(const npk_pci_device_t *device, uint32_t *tx_config) {
    if (!device || !tx_config) return false;
    uint32_t command_status = pci_config_read32(device->bus, device->slot,
                                                 device->function, 0x04U);
    if (command_status == UINT32_MAX) return false;
    uint16_t original_command = (uint16_t)command_status;

    for (uint8_t bar_index = 0; bar_index < 6U; ++bar_index) {
        npk_pci_bar_info_t bar;
        if (!pci_get_bar_info(device, bar_index, &bar) || !bar.base ||
            bar.size < RTL_REGISTER_WINDOW_MIN ||
            bar.size > RTL_REGISTER_WINDOW_MAX) continue;
        if (bar.is_io) {
            if (bar.base > UINT16_MAX ||
                bar.base + RTL_TX_CONFIG + sizeof(uint32_t) > UINT16_MAX) continue;
            if ((original_command & 1U) == 0)
                pci_config_write32(device->bus, device->slot, device->function,
                                   0x04U, (uint16_t)(original_command | 1U));
            uint32_t value = inl((uint16_t)(bar.base + RTL_TX_CONFIG));
            if ((original_command & 1U) == 0)
                pci_config_write32(device->bus, device->slot, device->function,
                                   0x04U, original_command);
            if (value != UINT32_MAX) {
                *tx_config = value;
                return true;
            }
            continue;
        }

        if ((original_command & 2U) == 0)
            pci_config_write32(device->bus, device->slot, device->function,
                               0x04U, (uint16_t)(original_command | 2U));
        volatile uint8_t *registers =
            (volatile uint8_t *)vmm_map_mmio(bar.base, (size_t)bar.size);
        uint32_t value = registers ?
            *(volatile uint32_t *)(registers + RTL_TX_CONFIG) : UINT32_MAX;
        if ((original_command & 2U) == 0)
            pci_config_write32(device->bus, device->slot, device->function,
                               0x04U, original_command);
        if (value != UINT32_MAX) {
            *tx_config = value;
            return true;
        }
    }
    return false;
}

size_t r8169_identify_devices(void) {
    status_record_count = 0;
    status_records_dropped = 0;
    device_state_count = 0;
    size_t supported_count = 0;
    for (size_t i = 0; i < pci_device_count(); ++i) {
        const npk_pci_device_t *device = pci_device_at(i);
        if (!is_supported_pci_id(device)) continue;

        uint64_t bdf = ((uint64_t)device->bus << 16) |
                       ((uint64_t)device->slot << 8) | device->function;
        LOG_INFOF("r8169", "Realtek Ethernet PCI BDF", bdf);
        uint32_t tx_config;
        if (!read_tx_config(device, &tx_config)) {
            log_message(LOG_WARN, "r8169", "register BAR unavailable; device left untouched");
            save_status_record(device, bdf, false, 0, NULL);
            continue;
        }
        uint16_t xid = (uint16_t)((tx_config >> 20) & RTL_TX_CONFIG_XID_MASK);
        const npk_r8169_xid_profile_t *profile = r8169_classify_xid(xid);
        size_t status_count_before = status_record_count;
        save_status_record(device, bdf, true, xid, profile);
        LOG_INFOF("r8169", "detected XID", xid);
        if (!profile) {
            log_message(LOG_WARN, "r8169", "XID not whitelisted; refusing initialization");
            continue;
        }
        LOG_INFOF("r8169", "whitelisted MAC version", profile->mac_version);
        log_message(LOG_INFO, "r8169", profile->model);
        r8169_status_record_t *record = status_record_count > status_count_before ?
            &status_records[status_record_count - 1U] : NULL;
        if (device_state_count < RTL_MAX_DEVICES) {
            r8169_device_state_t *state = &device_states[device_state_count];
            if (rtl_init_packet_io(device, state, profile)) {
                if (record) {
                    record->packet_io_ready = true;
                    memcpy(record->mac, state->netdev.mac, sizeof(record->mac));
                }
                ++device_state_count;
                log_message(LOG_INFO, "r8169", "RTL816x packet I/O configured; hardware validation required");
            } else {
                log_message(LOG_WARN, "r8169", "RTL816x packet I/O setup failed; device left stopped");
            }
        } else {
            log_message(LOG_WARN, "r8169", "packet-I/O device limit reached; device left stopped");
        }
        ++supported_count;
    }
    return supported_count;
}
