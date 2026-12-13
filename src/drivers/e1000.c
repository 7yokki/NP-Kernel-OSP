#include <npk/arch.h>
#include <npk/device_manager.h>
#include <npk/e1000.h>
#include <npk/log.h>
#include <npk/memory.h>
#include <npk/pci.h>
#include <npk/string.h>

#define E1000_VENDOR_ID 0x8086U
#define E1000_DEVICE_82540EM 0x100eU
#define E1000_CLASS_NETWORK 0x02U
#define E1000_SUBCLASS_ETHERNET 0x00U

#define E1000_MAX_DEVICES 4U
#define E1000_RING_COUNT 16U
#define E1000_RX_BUFFER_SIZE 2048U
#define E1000_DMA_PAGE_LIMIT (2U + 2U * E1000_RING_COUNT)
#define E1000_DMA_LIMIT 0x100000000ULL
#define E1000_BAR_SIZE_MIN 0x600ULL
#define E1000_BAR_SIZE_MAX 0x01000000ULL
#define E1000_RESET_POLL_LIMIT 100000U

/* Intel 8254x register offsets used by this legacy descriptor path. */
#define E1000_CTRL 0x0000U
#define E1000_STATUS 0x0008U
#define E1000_ICR 0x00c0U
#define E1000_IMC 0x00d8U
#define E1000_RCTL 0x0100U
#define E1000_TCTL 0x0400U
#define E1000_TIPG 0x0410U
#define E1000_RAL 0x5400U
#define E1000_RAH 0x5404U
#define E1000_MTA 0x5200U
#define E1000_MTA_COUNT 128U
#define E1000_RDBAL 0x2800U
#define E1000_RDBAH 0x2804U
#define E1000_RDLEN 0x2808U
#define E1000_RDH 0x2810U
#define E1000_RDT 0x2818U
#define E1000_TDBAL 0x3800U
#define E1000_TDBAH 0x3804U
#define E1000_TDLEN 0x3808U
#define E1000_TDH 0x3810U
#define E1000_TDT 0x3818U

#define E1000_CTRL_ASDE (1U << 5)
#define E1000_CTRL_SLU (1U << 6)
#define E1000_CTRL_RST (1U << 26)
#define E1000_RCTL_EN (1U << 1)
#define E1000_RCTL_BAM (1U << 15)
#define E1000_RCTL_SECRC (1U << 26)
#define E1000_TCTL_EN (1U << 1)
#define E1000_TCTL_PSP (1U << 3)
#define E1000_TCTL_CT_SHIFT 4U
#define E1000_TCTL_COLD_SHIFT 12U
#define E1000_TX_CMD_EOP (1U << 0)
#define E1000_TX_CMD_IFCS (1U << 1)
#define E1000_TX_CMD_RS (1U << 3)
#define E1000_RX_STATUS_DD (1U << 0)
#define E1000_RX_STATUS_EOP (1U << 1)
#define E1000_TX_STATUS_DD (1U << 0)
#define E1000_RAH_AV (1U << 31)
#define E1000_STATUS_LU (1U << 1)

#define E1000_EINVAL 22
#define E1000_EAGAIN 11
#define E1000_ENODEV 19
#define E1000_ENOMEM 12
#define E1000_EIO 5
#define E1000_EBUSY 16
#define E1000_ENOSPC 28
#define E1000_EMSGSIZE 90
#define E1000_EEXIST 17

/* Legacy descriptors are specified as 16-byte structures by the 8254x SDM. */
typedef struct NPK_PACKED {
    uint64_t address;
    uint16_t length;
    uint16_t checksum;
    uint8_t status;
    uint8_t errors;
    uint16_t special;
} e1000_rx_desc_t;

typedef struct NPK_PACKED {
    uint64_t address;
    uint16_t length;
    uint8_t checksum_offset;
    uint8_t command;
    uint8_t status;
    uint8_t checksum_start;
    uint16_t special;
} e1000_tx_desc_t;

_Static_assert(sizeof(e1000_rx_desc_t) == 16U, "e1000 RX descriptor must be 16 bytes");
_Static_assert(sizeof(e1000_tx_desc_t) == 16U, "e1000 TX descriptor must be 16 bytes");

struct e1000_device;
typedef struct e1000_device e1000_device_t;

static void e1000_poll_callback(npk_netdev_t *netdev);
static bool initialize_device(e1000_device_t *device, const npk_pci_device_t *pci,
                              size_t name_index);

struct e1000_device {
    const npk_pci_device_t *pci;
    volatile uint8_t *mmio;
    uint64_t bar_size;
    uint16_t pci_command_original;
    bool pci_command_changed;

    volatile e1000_rx_desc_t *rx_ring;
    volatile e1000_tx_desc_t *tx_ring;
    paddr_t rx_ring_phys;
    paddr_t tx_ring_phys;
    paddr_t rx_buffers[E1000_RING_COUNT];
    paddr_t tx_buffers[E1000_RING_COUNT];
    paddr_t dma_pages[E1000_DMA_PAGE_LIMIT];
    size_t dma_page_count;

    uint16_t rx_next;
    uint16_t tx_next;
    uint16_t tx_clean;
    uint16_t tx_pending;
    bool initialized;

    npk_netdev_t netdev;
};

static e1000_device_t e1000_devices[E1000_MAX_DEVICES];
static size_t device_count;
static bool driver_registered;
static bool first_rx_logged;
static bool first_tx_logged;
static const char *const e1000_names[E1000_MAX_DEVICES] = {
    "e1000", "e10001", "e10002", "e10003"
};

static void log_mac_address(const uint8_t mac[6]) {
    static const char hex[] = "0123456789abcdef";
    char line[22] = "MAC=";
    size_t offset = 4U;
    for (size_t i = 0; i < 6U; ++i) {
        if (i) line[offset++] = ':';
        line[offset++] = hex[mac[i] >> 4];
        line[offset++] = hex[mac[i] & 0x0fU];
    }
    line[offset] = '\0';
    log_message(LOG_INFO, "e1000", line);
}

static void e1000_dma_barrier(void) {
    /* x86 is cache coherent, but ownership changes still need an ordering fence. */
    __asm__ volatile("mfence" ::: "memory");
}

static bool dma_range_valid(paddr_t address, size_t length) {
    uint64_t count = (uint64_t)length;
    return address < E1000_DMA_LIMIT && count <= E1000_DMA_LIMIT - address;
}

static void *alloc_dma_page(e1000_device_t *device, paddr_t *physical) {
    if (!device || !physical || device->dma_page_count >= E1000_DMA_PAGE_LIMIT)
        return NULL;
    paddr_t page = pmm_alloc_page();
    if (!page || !dma_range_valid(page, NPK_PAGE_SIZE)) {
        if (page) pmm_free_page(page);
        return NULL;
    }
    void *virtual_address = phys_to_virt(page);
    if (!virtual_address) {
        pmm_free_page(page);
        return NULL;
    }
    memset(virtual_address, 0, NPK_PAGE_SIZE);
    device->dma_pages[device->dma_page_count++] = page;
    *physical = page;
    return virtual_address;
}

static void free_dma_pages(e1000_device_t *device) {
    if (!device) return;
    while (device->dma_page_count) {
        --device->dma_page_count;
        pmm_free_page(device->dma_pages[device->dma_page_count]);
    }
}

static volatile uint32_t *e1000_reg(e1000_device_t *device, uint32_t offset) {
    if (!device || !device->mmio || ((offset & 3U) != 0) ||
        (uint64_t)offset > device->bar_size ||
        device->bar_size - (uint64_t)offset < sizeof(uint32_t)) return NULL;
    return (volatile uint32_t *)(device->mmio + offset);
}

static uint32_t e1000_read32(e1000_device_t *device, uint32_t offset) {
    volatile uint32_t *reg = e1000_reg(device, offset);
    if (!reg) return UINT32_MAX;
    uint32_t value = *reg;
    compiler_barrier();
    return value;
}

static bool e1000_write32(e1000_device_t *device, uint32_t offset, uint32_t value) {
    volatile uint32_t *reg = e1000_reg(device, offset);
    if (!reg) return false;
    *reg = value;
    compiler_barrier();
    return true;
}

static bool supported_pci_device(const npk_pci_device_t *device) {
    return device && device->vendor_id == E1000_VENDOR_ID &&
           device->device_id == E1000_DEVICE_82540EM &&
           device->class_code == E1000_CLASS_NETWORK &&
           device->subclass == E1000_SUBCLASS_ETHERNET;
}

static const npk_pci_device_t *find_pci_function(uint8_t bus, uint8_t slot,
                                                 uint8_t function) {
    for (size_t i = 0; i < pci_device_count(); ++i) {
        const npk_pci_device_t *device = pci_device_at(i);
        if (device && device->bus == bus && device->slot == slot &&
            device->function == function) return device;
    }
    return NULL;
}

static int e1000_probe(npk_device_t *registered_device) {
    if (!registered_device ||
        registered_device->identity.bus != NPK_DEVICE_BUS_PCI ||
        registered_device->identity.location > 0x00ffffffU)
        return -E1000_EINVAL;
    if (device_count >= E1000_MAX_DEVICES) return -E1000_ENOSPC;

    uint64_t location = registered_device->identity.location;
    uint8_t bus = (uint8_t)(location >> 16);
    uint8_t slot = (uint8_t)(location >> 8);
    uint8_t function = (uint8_t)location;
    if (slot >= 32U || function >= 8U) return -E1000_EINVAL;
    const npk_pci_device_t *pci = find_pci_function(bus, slot, function);
    if (!supported_pci_device(pci)) return -E1000_ENODEV;

    e1000_device_t *device = &e1000_devices[device_count];
    if (!initialize_device(device, pci, device_count)) return -E1000_EIO;
    ++device_count;
    return 0;
}

static const npk_device_id_t e1000_ids[] = {{
    .bus = NPK_DEVICE_BUS_PCI,
    .match_flags = NPK_DEVICE_MATCH_VENDOR | NPK_DEVICE_MATCH_PRODUCT |
                   NPK_DEVICE_MATCH_CLASS | NPK_DEVICE_MATCH_SUBCLASS,
    .vendor_id = E1000_VENDOR_ID,
    .product_id = E1000_DEVICE_82540EM,
    .class_code = E1000_CLASS_NETWORK,
    .subclass = E1000_SUBCLASS_ETHERNET
}};

static const npk_device_driver_t e1000_driver = {
    .name = "e1000",
    .ids = e1000_ids,
    .id_count = sizeof(e1000_ids) / sizeof(e1000_ids[0]),
    .probe = e1000_probe
};

static bool valid_bar0(const npk_pci_device_t *pci, npk_pci_bar_info_t *bar) {
    if (!pci || !bar || !pci_get_bar_info(pci, 0, bar) || bar->is_io ||
        !bar->base || bar->size < E1000_BAR_SIZE_MIN ||
        bar->size > E1000_BAR_SIZE_MAX ||
        bar->base > UINT64_MAX - bar->size || bar->size > (uint64_t)SIZE_MAX)
        return false;
    return true;
}

static bool enable_pci_memory_and_bus_master(e1000_device_t *device) {
    if (!device || !device->pci) return false;
    uint32_t command_status = pci_config_read32(device->pci->bus, device->pci->slot,
                                                 device->pci->function, 0x04U);
    if (command_status == UINT32_MAX) return false;
    device->pci_command_original = (uint16_t)command_status;
    uint16_t enabled = (uint16_t)(device->pci_command_original | 0x0006U);
    if (enabled == device->pci_command_original) return true;

    /* pci_config_write32 writes the command half without inventing any bits. */
    pci_config_write32(device->pci->bus, device->pci->slot, device->pci->function,
                       0x04U, enabled);
    device->pci_command_changed = true;
    uint32_t verify = pci_config_read32(device->pci->bus, device->pci->slot,
                                        device->pci->function, 0x04U);
    if (verify == UINT32_MAX || (((uint16_t)verify & 0x0006U) != 0x0006U))
        return false;
    return true;
}

static void restore_pci_command(e1000_device_t *device) {
    if (!device || !device->pci || !device->pci_command_changed) return;
    pci_config_write32(device->pci->bus, device->pci->slot, device->pci->function,
                       0x04U, device->pci_command_original);
    device->pci_command_changed = false;
}

static bool reset_controller(e1000_device_t *device) {
    uint32_t control = e1000_read32(device, E1000_CTRL);
    if (control == UINT32_MAX || !e1000_write32(device, E1000_CTRL, control | E1000_CTRL_RST))
        return false;

    for (uint32_t poll = 0; poll < E1000_RESET_POLL_LIMIT; ++poll) {
        uint32_t value = e1000_read32(device, E1000_CTRL);
        if (value == UINT32_MAX) return false;
        if ((value & E1000_CTRL_RST) == 0) {
            /* Autonegotiation/link-up is left to the controller, but the MAC is enabled. */
            return e1000_write32(device, E1000_CTRL,
                                 (value & ~E1000_CTRL_RST) | E1000_CTRL_ASDE | E1000_CTRL_SLU) &&
                   e1000_write32(device, E1000_IMC, UINT32_MAX) &&
                   e1000_read32(device, E1000_ICR) != UINT32_MAX;
        }
        __asm__ volatile("pause");
    }
    return false;
}

static bool read_station_address(e1000_device_t *device, uint8_t mac[6]) {
    if (!device || !mac) return false;
    uint32_t low = e1000_read32(device, E1000_RAL);
    uint32_t high = e1000_read32(device, E1000_RAH);
    if (low == UINT32_MAX || high == UINT32_MAX || (high & E1000_RAH_AV) == 0) {
        LOG_INFOF("e1000", "RAL station register", low);
        LOG_INFOF("e1000", "RAH station register", high);
        return false;
    }
    mac[0] = (uint8_t)low;
    mac[1] = (uint8_t)(low >> 8);
    mac[2] = (uint8_t)(low >> 16);
    mac[3] = (uint8_t)(low >> 24);
    mac[4] = (uint8_t) (high >> 0);
    mac[5] = (uint8_t)(high >> 8);

    bool all_zero = true;
    bool all_ff = true;
    for (size_t i = 0; i < 6U; ++i) {
        if (mac[i] != 0) all_zero = false;
        if (mac[i] != 0xffU) all_ff = false;
    }
    return !all_zero && !all_ff && (mac[0] & 1U) == 0;
}

static bool setup_rings(e1000_device_t *device) {
    if (!device) return false;
    void *rx_ring_memory = alloc_dma_page(device, &device->rx_ring_phys);
    void *tx_ring_memory = alloc_dma_page(device, &device->tx_ring_phys);
    if (!rx_ring_memory || !tx_ring_memory ||
        !dma_range_valid(device->rx_ring_phys, E1000_RING_COUNT * sizeof(e1000_rx_desc_t)) ||
        !dma_range_valid(device->tx_ring_phys, E1000_RING_COUNT * sizeof(e1000_tx_desc_t)))
        return false;
    device->rx_ring = (volatile e1000_rx_desc_t *)rx_ring_memory;
    device->tx_ring = (volatile e1000_tx_desc_t *)tx_ring_memory;

    for (uint16_t i = 0; i < E1000_RING_COUNT; ++i) {
        if (!alloc_dma_page(device, &device->rx_buffers[i]) ||
            !alloc_dma_page(device, &device->tx_buffers[i]) ||
            !dma_range_valid(device->rx_buffers[i], E1000_RX_BUFFER_SIZE) ||
            !dma_range_valid(device->tx_buffers[i], E1000_RX_BUFFER_SIZE))
            return false;
        device->rx_ring[i].address = device->rx_buffers[i];
        device->rx_ring[i].length = 0;
        device->rx_ring[i].checksum = 0;
        device->rx_ring[i].status = 0;
        device->rx_ring[i].errors = 0;
        device->rx_ring[i].special = 0;

        device->tx_ring[i].address = device->tx_buffers[i];
        device->tx_ring[i].length = 0;
        device->tx_ring[i].checksum_offset = 0;
        device->tx_ring[i].command = 0;
        device->tx_ring[i].status = E1000_RX_STATUS_DD;
        device->tx_ring[i].checksum_start = 0;
        device->tx_ring[i].special = 0;
    }
    e1000_dma_barrier();

    uint32_t ring_bytes = E1000_RING_COUNT * sizeof(e1000_rx_desc_t);
    if (!e1000_write32(device, E1000_RCTL, 0) ||
        !e1000_write32(device, E1000_RDBAL, (uint32_t)device->rx_ring_phys) ||
        !e1000_write32(device, E1000_RDBAH, (uint32_t)(device->rx_ring_phys >> 32)) ||
        !e1000_write32(device, E1000_RDLEN, ring_bytes) ||
        !e1000_write32(device, E1000_RDH, 0) ||
        !e1000_write32(device, E1000_RDT, E1000_RING_COUNT - 1U) ||
        !e1000_write32(device, E1000_TCTL, 0) ||
        !e1000_write32(device, E1000_TDBAL, (uint32_t)device->tx_ring_phys) ||
        !e1000_write32(device, E1000_TDBAH, (uint32_t)(device->tx_ring_phys >> 32)) ||
        !e1000_write32(device, E1000_TDLEN, ring_bytes) ||
        !e1000_write32(device, E1000_TDH, 0) ||
        !e1000_write32(device, E1000_TDT, 0) ||
        !e1000_write32(device, E1000_TIPG, 10U | (8U << 10) | (6U << 20)) ||
        !e1000_write32(device, E1000_TCTL,
                       E1000_TCTL_EN | E1000_TCTL_PSP |
                       (0x10U << E1000_TCTL_CT_SHIFT) |
                       (0x40U << E1000_TCTL_COLD_SHIFT)) ||
        !e1000_write32(device, E1000_RCTL,
                       E1000_RCTL_EN | E1000_RCTL_BAM | E1000_RCTL_SECRC))
        return false;

    for (uint32_t index = 0; index < E1000_MTA_COUNT; ++index)
        if (!e1000_write32(device, E1000_MTA + index * sizeof(uint32_t), 0)) return false;

    e1000_dma_barrier();
    uint32_t rctl = e1000_read32(device, E1000_RCTL);
    uint32_t tctl = e1000_read32(device, E1000_TCTL);
    return rctl != UINT32_MAX && tctl != UINT32_MAX &&
           (rctl & E1000_RCTL_EN) != 0 && (tctl & E1000_TCTL_EN) != 0;
}

static void disable_device(e1000_device_t *device) {
    if (!device || !device->mmio) return;
    (void)e1000_write32(device, E1000_RCTL, 0);
    (void)e1000_write32(device, E1000_TCTL, 0);
    (void)e1000_write32(device, E1000_IMC, UINT32_MAX);
    e1000_dma_barrier();
}

static void abandon_device(e1000_device_t *device) {
    if (!device) return;
    disable_device(device);
    restore_pci_command(device);
    free_dma_pages(device);
    memset(device, 0, sizeof(*device));
}

static bool initialize_device(e1000_device_t *device, const npk_pci_device_t *pci,
                              size_t name_index) {
    if (!device || !pci || name_index >= E1000_MAX_DEVICES) return false;
    memset(device, 0, sizeof(*device));
    device->pci = pci;

    npk_pci_bar_info_t bar;
    if (!valid_bar0(pci, &bar)) {
        log_message(LOG_WARN, "e1000", "82540EM BAR0 is not a bounded MMIO BAR");
        return false;
    }
    device->bar_size = bar.size;
    device->mmio = (volatile uint8_t *)vmm_map_mmio(bar.base, (size_t)bar.size);
    if (!device->mmio) {
        log_message(LOG_WARN, "e1000", "82540EM BAR0 MMIO mapping failed");
        return false;
    }
    if (!enable_pci_memory_and_bus_master(device)) {
        log_message(LOG_WARN, "e1000", "PCI memory/bus-master enable failed");
        abandon_device(device);
        return false;
    }
    if (!reset_controller(device)) {
        log_message(LOG_WARN, "e1000", "82540EM reset timed out or was unreadable");
        abandon_device(device);
        return false;
    }

    uint8_t mac[6];
    if (!read_station_address(device, mac)) {
        log_message(LOG_WARN, "e1000", "82540EM station MAC is invalid or unavailable");
        abandon_device(device);
        return false;
    }
    if (!setup_rings(device)) {
        log_message(LOG_WARN, "e1000", "82540EM DMA ring or buffer setup failed");
        abandon_device(device);
        return false;
    }

    device->netdev.name = e1000_names[name_index];
    memcpy(device->netdev.mac, mac, sizeof(mac));
    device->netdev.mtu = NPK_NETDEV_MTU;
    uint32_t status = e1000_read32(device, E1000_STATUS);
    if (status == UINT32_MAX) {
        abandon_device(device);
        return false;
    }
    device->netdev.link_up = (status & E1000_STATUS_LU) != 0;
    device->netdev.driver_data = device;
    device->netdev.poll = e1000_poll_callback;
    device->netdev.transmit = e1000_transmit;
    device->initialized = true;
    if (!netdev_register(&device->netdev)) {
        log_message(LOG_WARN, "e1000", "netdev registration failed");
        abandon_device(device);
        return false;
    }
    LOG_INFOF("e1000", "registered QEMU 82540EM PCI BDF",
              ((uint64_t)pci->bus << 16) | ((uint64_t)pci->slot << 8) | pci->function);
    log_mac_address(device->netdev.mac);
    LOG_INFOF("e1000", "BAR0 physical base", bar.base);
    return true;
}

static void e1000_poll_one(e1000_device_t *device) {
    if (!device || !device->initialized || !device->rx_ring) return;
    uint32_t status = e1000_read32(device, E1000_STATUS);
    if (status != UINT32_MAX) {
        bool link_up = (status & E1000_STATUS_LU) != 0;
        if (link_up != device->netdev.link_up) {
            device->netdev.link_up = link_up;
            log_message(LOG_INFO, "e1000", link_up ? "link up" : "link down");
        }
    }
    for (uint16_t count = 0; count < E1000_RING_COUNT; ++count) {
        uint16_t index = device->rx_next;
        volatile e1000_rx_desc_t *descriptor = &device->rx_ring[index];
        e1000_dma_barrier();
        uint8_t status = descriptor->status;
        if ((status & E1000_RX_STATUS_DD) == 0) break;

        uint16_t length = descriptor->length;
        bool valid = (status & E1000_RX_STATUS_EOP) != 0 &&
                     descriptor->errors == 0 && length >= 14U &&
                     length <= NPK_NETDEV_FRAME_MAX && length <= E1000_RX_BUFFER_SIZE;
        if (valid) {
            const uint8_t *frame = (const uint8_t *)phys_to_virt(device->rx_buffers[index]);
            if (frame) {
                if (!first_rx_logged) {
                    first_rx_logged = true;
                    LOG_INFOF("e1000", "first received frame bytes", length);
                }
                netdev_deliver_rx(&device->netdev, frame, length);
            }
            else ++device->netdev.rx_dropped;
        } else {
            ++device->netdev.rx_dropped;
        }

        descriptor->length = 0;
        descriptor->checksum = 0;
        descriptor->errors = 0;
        descriptor->special = 0;
        descriptor->status = 0;
        e1000_dma_barrier();
        (void)e1000_write32(device, E1000_RDT, index);
        device->rx_next = (uint16_t)((index + 1U) % E1000_RING_COUNT);
    }
}

static void e1000_poll_callback(npk_netdev_t *netdev) {
    if (!netdev || !netdev->driver_data) return;
    e1000_poll_one((e1000_device_t *)netdev->driver_data);
}

static void reclaim_tx(e1000_device_t *device) {
    if (!device || !device->tx_ring) return;
    while (device->tx_pending) {
        volatile e1000_tx_desc_t *descriptor = &device->tx_ring[device->tx_clean];
        e1000_dma_barrier();
        if ((descriptor->status & E1000_TX_STATUS_DD) == 0) break;
        descriptor->status = E1000_TX_STATUS_DD;
        --device->tx_pending;
        device->tx_clean = (uint16_t)((device->tx_clean + 1U) % E1000_RING_COUNT);
    }
}

int e1000_transmit(npk_netdev_t *netdev, const uint8_t *frame, size_t length) {
    if (!netdev || !netdev->driver_data || !frame) return -E1000_EINVAL;
    e1000_device_t *device = (e1000_device_t *)netdev->driver_data;
    if (!device->initialized || &device->netdev != netdev) return -E1000_ENODEV;
    if (length < 14U || length > NPK_NETDEV_FRAME_MAX || length > E1000_RX_BUFFER_SIZE)
        return -E1000_EMSGSIZE;

    reclaim_tx(device);
    if (device->tx_pending >= E1000_RING_COUNT) return -E1000_EAGAIN;
    uint16_t index = device->tx_next;
    volatile e1000_tx_desc_t *descriptor = &device->tx_ring[index];
    uint8_t *buffer = (uint8_t *)phys_to_virt(device->tx_buffers[index]);
    if (!buffer) return -E1000_ENODEV;
    memcpy(buffer, frame, length);

    descriptor->address = device->tx_buffers[index];
    descriptor->length = (uint16_t)length;
    descriptor->checksum_offset = 0;
    descriptor->checksum_start = 0;
    descriptor->special = 0;
    descriptor->status = 0;
    descriptor->command = E1000_TX_CMD_EOP | E1000_TX_CMD_IFCS | E1000_TX_CMD_RS;
    e1000_dma_barrier();
    if (!e1000_write32(device, E1000_TDT, (uint32_t)((index + 1U) % E1000_RING_COUNT)))
        return -E1000_EIO;
    device->tx_next = (uint16_t)((index + 1U) % E1000_RING_COUNT);
    ++device->tx_pending;
    if (!first_tx_logged) {
        first_tx_logged = true;
        LOG_INFOF("e1000", "first transmitted frame bytes", length);
    }
    return 0;
}

size_t e1000_poll(void) {
    size_t before = 0;
    for (size_t i = 0; i < device_count; ++i) {
        if (e1000_devices[i].initialized) before += e1000_devices[i].netdev.rx_packets;
        e1000_poll_one(&e1000_devices[i]);
    }
    size_t after = 0;
    for (size_t i = 0; i < device_count; ++i)
        if (e1000_devices[i].initialized) after += e1000_devices[i].netdev.rx_packets;
    return after - before;
}

int e1000_register_driver(void) {
    if (driver_registered) return -E1000_EEXIST;
    int result = devmgr_register_driver(&e1000_driver);
    if (result == 0) driver_registered = true;
    return result;
}
