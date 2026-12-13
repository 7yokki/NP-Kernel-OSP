#include <npk/ahci.h>
#include <npk/arch.h>
#include <npk/block.h>
#include <npk/device_manager.h>
#include <npk/heap.h>
#include <npk/log.h>
#include <npk/memory.h>
#include <npk/pci.h>
#include <npk/string.h>

#define AHCI_CLASS_MASS_STORAGE 0x01U
#define AHCI_SUBCLASS_SATA 0x06U
#define AHCI_PROGIF 0x01U
#define AHCI_MMIO_MAX (1024U * 1024U)
#define AHCI_PORT_BASE 0x100U
#define AHCI_PORT_STRIDE 0x80U
#define AHCI_POLL_LIMIT 20000000U
#define AHCI_DMA_PAGES NPK_BLOCK_MAX_TRANSFER_SECTORS / 8U
#define AHCI_FIS_BYTES 256U

#define AHCI_CAP 0x00U
#define AHCI_GHC 0x04U
#define AHCI_IS 0x08U
#define AHCI_PI 0x0cU
#define AHCI_VS 0x10U
#define AHCI_CAP2 0x24U
#define AHCI_BOHC 0x28U
#define AHCI_GHC_IE (1U << 1)
#define AHCI_GHC_AE (1U << 31)
#define AHCI_CAP_S64A (1U << 31)
#define AHCI_CAP2_BOH (1U << 0)
#define AHCI_BOHC_BOS (1U << 0)
#define AHCI_BOHC_OOS (1U << 1)
#define AHCI_BOHC_BB (1U << 4)

#define PORT_CLB 0x00U
#define PORT_CLBU 0x04U
#define PORT_FB 0x08U
#define PORT_FBU 0x0cU
#define PORT_IS 0x10U
#define PORT_IE 0x14U
#define PORT_CMD 0x18U
#define PORT_TFD 0x20U
#define PORT_SIG 0x24U
#define PORT_SSTS 0x28U
#define PORT_SERR 0x30U
#define PORT_CI 0x38U
#define PORT_CMD_ST (1U << 0)
#define PORT_CMD_FRE (1U << 4)
#define PORT_CMD_FR (1U << 14)
#define PORT_CMD_CR (1U << 15)
#define PORT_IS_TFES (1U << 30)
#define PORT_TFD_ERR (1U << 0)
#define PORT_TFD_DRQ (1U << 3)
#define PORT_TFD_BSY (1U << 7)
#define SATA_SIG_ATA 0x00000101U
#define ATA_CMD_IDENTIFY 0xecU
#define ATA_CMD_READ_DMA 0xc8U
#define ATA_CMD_WRITE_DMA 0xcaU
#define ATA_CMD_FLUSH_CACHE 0xe7U
#define ATA_CMD_FLUSH_CACHE_EXT 0xeaU
#define ATA_IDENTIFY_LBA (1U << 9)
#define ATA_LBA28_LIMIT 0x10000000ULL

#define FIS_TYPE_REG_H2D 0x27U
#define FIS_COMMAND (1U << 7)
#define FIS_LBA (1U << 6)
#define AHCI_PRDT_IOC (1U << 31)
#define AHCI_PRDT_DBC_MASK 0x003fffffU
#define AHCI_CMD_FIS_DWORDS 5U
#define AHCI_CMD_WRITE (1U << 6)
#define AHCI_MAX_PRDT AHCI_DMA_PAGES

_Static_assert(AHCI_DMA_PAGES > 0, "AHCI DMA page buffer must not be empty");

typedef struct {
    uint16_t flags;
    uint16_t prdt_length;
    uint32_t transferred_bytes;
    uint32_t table_low;
    uint32_t table_high;
    uint32_t reserved[4];
} ahci_command_header_t;

_Static_assert(sizeof(ahci_command_header_t) == 32, "AHCI command header layout");

typedef struct {
    uint32_t data_low;
    uint32_t data_high;
    uint32_t reserved;
    uint32_t byte_count_and_ioc;
} ahci_prdt_entry_t;

_Static_assert(sizeof(ahci_prdt_entry_t) == 16, "AHCI PRDT layout");

typedef struct {
    uint8_t fis[64];
    uint8_t atapi[16];
    uint8_t reserved[48];
    ahci_prdt_entry_t prdt[AHCI_MAX_PRDT];
} ahci_command_table_t;

_Static_assert(sizeof(ahci_command_table_t) <= NPK_PAGE_SIZE, "AHCI command table fits in one page");

typedef struct {
    bool registered;
    bool active;
    bool quarantined;
    bool supports_64bit_dma;
    uint8_t bus;
    uint8_t slot;
    uint8_t function;
    uint8_t port_number;
    uint16_t pci_command_original;
    bool pci_command_modified;
    uint64_t bar_size;
    volatile uint8_t *mmio;
    volatile uint8_t *port;
    paddr_t command_list_phys;
    paddr_t fis_phys;
    paddr_t command_table_phys;
    ahci_command_header_t *command_list;
    ahci_command_table_t *command_table;
    paddr_t dma_pages[AHCI_DMA_PAGES];
    size_t dma_page_count;
    npk_block_device_t block_device;
    volatile uint32_t io_lock;
} ahci_controller_t;

static ahci_controller_t controller;
static const char ahci_disk_name[] = "SATA AHCI DMA";

static uint32_t mmio_read32(uint32_t offset) {
    if (!controller.mmio || offset > controller.bar_size || controller.bar_size - offset < sizeof(uint32_t))
        return UINT32_MAX;
    return *(volatile uint32_t *)(controller.mmio + offset);
}

static void mmio_write32(uint32_t offset, uint32_t value) {
    if (!controller.mmio || offset > controller.bar_size || controller.bar_size - offset < sizeof(uint32_t))
        return;
    *(volatile uint32_t *)(controller.mmio + offset) = value;
}

static uint32_t port_read(uint32_t offset) {
    if (!controller.port) return UINT32_MAX;
    return *(volatile uint32_t *)(controller.port + offset);
}

static void port_write(uint32_t offset, uint32_t value) {
    if (!controller.port) return;
    *(volatile uint32_t *)(controller.port + offset) = value;
}

static void dma_barrier(void) {
    __asm__ volatile("mfence" ::: "memory");
}

static bool wait_mask(volatile uint8_t *base, uint32_t offset, uint32_t mask, uint32_t expected) {
    volatile uint32_t *reg = (volatile uint32_t *)(base + offset);
    for (uint32_t i = 0; i < AHCI_POLL_LIMIT; ++i) {
        if ((*reg & mask) == expected) return true;
        __asm__ volatile("pause");
    }
    return false;
}

static bool dma_address_valid(paddr_t physical, size_t length) {
    if (!physical || !length || physical > UINT64_MAX - (length - 1U)) return false;
    if (!controller.supports_64bit_dma && physical + length - 1U > UINT32_MAX) return false;
    return true;
}

static bool allocate_dma_page(paddr_t *physical, void **virtual_address) {
    paddr_t page = pmm_alloc_page();
    if (!page || !dma_address_valid(page, NPK_PAGE_SIZE)) {
        if (page) pmm_free_page(page);
        return false;
    }
    void *address = phys_to_virt(page);
    memset(address, 0, NPK_PAGE_SIZE);
    *physical = page;
    *virtual_address = address;
    return true;
}

static bool allocate_dma_resources(void) {
    void *virtual_address = NULL;
    if (!allocate_dma_page(&controller.command_list_phys, &virtual_address)) return false;
    controller.command_list = (ahci_command_header_t *)virtual_address;
    if (!allocate_dma_page(&controller.fis_phys, &virtual_address)) return false;
    if ((controller.fis_phys & (AHCI_FIS_BYTES - 1U)) != 0) return false;
    if (!allocate_dma_page(&controller.command_table_phys, &virtual_address)) return false;
    controller.command_table = (ahci_command_table_t *)virtual_address;
    for (size_t i = 0; i < AHCI_DMA_PAGES; ++i) {
        if (!allocate_dma_page(&controller.dma_pages[i], &virtual_address)) return false;
        ++controller.dma_page_count;
    }
    return true;
}

static void release_dma_resources(void) {
    for (size_t i = 0; i < controller.dma_page_count; ++i) {
        if (controller.dma_pages[i]) pmm_free_page(controller.dma_pages[i]);
        controller.dma_pages[i] = 0;
    }
    controller.dma_page_count = 0;
    if (controller.command_table_phys) pmm_free_page(controller.command_table_phys);
    if (controller.fis_phys) pmm_free_page(controller.fis_phys);
    if (controller.command_list_phys) pmm_free_page(controller.command_list_phys);
    controller.command_table_phys = 0;
    controller.fis_phys = 0;
    controller.command_list_phys = 0;
    controller.command_table = NULL;
    controller.command_list = NULL;
}

static bool stop_port(void) {
    if (!controller.port) return true;
    uint32_t command = port_read(PORT_CMD);
    if (command == UINT32_MAX) return false;
    port_write(PORT_CMD, command & ~PORT_CMD_ST);
    if (!wait_mask(controller.port, PORT_CMD, PORT_CMD_CR, 0)) return false;
    command = port_read(PORT_CMD) & ~PORT_CMD_FRE;
    port_write(PORT_CMD, command);
    if (!wait_mask(controller.port, PORT_CMD, PORT_CMD_FR, 0)) return false;
    return port_read(PORT_CI) == 0;
}

static bool start_port(void) {
    uint32_t command = port_read(PORT_CMD);
    if (command == UINT32_MAX) return false;
    port_write(PORT_CMD, command | PORT_CMD_FRE);
    if (!wait_mask(controller.port, PORT_CMD, PORT_CMD_FR, PORT_CMD_FR)) return false;
    command = port_read(PORT_CMD);
    port_write(PORT_CMD, command | PORT_CMD_ST);
    return wait_mask(controller.port, PORT_CMD, PORT_CMD_CR, PORT_CMD_CR);
}

static void setup_prdt(size_t byte_count, uint16_t *entry_count) {
    size_t entries = (byte_count + NPK_PAGE_SIZE - 1U) / NPK_PAGE_SIZE;
    size_t remaining = byte_count;
    for (size_t i = 0; i < entries; ++i) {
        size_t amount = remaining < NPK_PAGE_SIZE ? remaining : NPK_PAGE_SIZE;
        ahci_prdt_entry_t *entry = &controller.command_table->prdt[i];
        entry->data_low = (uint32_t)controller.dma_pages[i];
        entry->data_high = (uint32_t)(controller.dma_pages[i] >> 32);
        entry->reserved = 0;
        entry->byte_count_and_ioc = (uint32_t)(amount - 1U) & AHCI_PRDT_DBC_MASK;
        if (i + 1U == entries) entry->byte_count_and_ioc |= AHCI_PRDT_IOC;
        remaining -= amount;
    }
    *entry_count = (uint16_t)entries;
}

static int issue_command(uint8_t command_code, uint64_t lba, uint16_t sectors,
                         bool write, size_t byte_count) {
    if (!controller.port || !controller.command_list || !controller.command_table) return -19;
    if (sectors > 128U || lba >= ATA_LBA28_LIMIT ||
        (uint64_t)sectors > ATA_LBA28_LIMIT - lba) return -22;
    if (byte_count > AHCI_DMA_PAGES * NPK_PAGE_SIZE) return -22;

    for (uint32_t i = 0; i < AHCI_POLL_LIMIT; ++i) {
        uint32_t task_file = port_read(PORT_TFD);
        if (task_file == UINT32_MAX) return -5;
        if ((task_file & (PORT_TFD_BSY | PORT_TFD_DRQ)) == 0) break;
        if (i + 1U == AHCI_POLL_LIMIT) return -110;
        __asm__ volatile("pause");
    }

    memset(controller.command_list, 0, NPK_PAGE_SIZE);
    memset(controller.command_table, 0, NPK_PAGE_SIZE);
    ahci_command_header_t *header = &controller.command_list[0];
    header->flags = AHCI_CMD_FIS_DWORDS;
    uint16_t prdt_count = 0;
    if (byte_count) setup_prdt(byte_count, &prdt_count);
    header->prdt_length = prdt_count;
    if (write) header->flags |= AHCI_CMD_WRITE;
    header->table_low = (uint32_t)controller.command_table_phys;
    header->table_high = (uint32_t)(controller.command_table_phys >> 32);

    uint8_t *fis = controller.command_table->fis;
    fis[0] = FIS_TYPE_REG_H2D;
    fis[1] = FIS_COMMAND;
    fis[2] = command_code;
    if (command_code == ATA_CMD_READ_DMA || command_code == ATA_CMD_WRITE_DMA) {
        fis[4] = (uint8_t)lba;
        fis[5] = (uint8_t)(lba >> 8);
        fis[6] = (uint8_t)(lba >> 16);
        fis[7] = (uint8_t)(FIS_LBA | ((lba >> 24) & 0x0fU));
        fis[12] = (uint8_t)sectors;
    }

    port_write(PORT_IS, UINT32_MAX);
    port_write(PORT_SERR, UINT32_MAX);
    dma_barrier();
    port_write(PORT_CI, 1U);
    bool completed = false;
    for (uint32_t i = 0; i < AHCI_POLL_LIMIT; ++i) {
        uint32_t status = port_read(PORT_IS);
        if (status == UINT32_MAX || (status & PORT_IS_TFES)) return -5;
        if ((port_read(PORT_CI) & 1U) == 0) { completed = true; break; }
        __asm__ volatile("pause");
    }
    dma_barrier();
    if (!completed) return -110;
    uint32_t task_file = port_read(PORT_TFD);
    if (task_file == UINT32_MAX || (task_file & PORT_TFD_ERR)) return -5;
    port_write(PORT_IS, UINT32_MAX);
    return 0;
}

static int ahci_identify(void) {
    memset(phys_to_virt(controller.dma_pages[0]), 0, NPK_PAGE_SIZE);
    int result = issue_command(ATA_CMD_IDENTIFY, 0, 0, false, NPK_SECTOR_SIZE);
    if (result != 0) return result;
    const uint16_t *identify = (const uint16_t *)phys_to_virt(controller.dma_pages[0]);
    if ((identify[49] & ATA_IDENTIFY_LBA) == 0) return -95;
    uint64_t sectors = (uint64_t)identify[60] | ((uint64_t)identify[61] << 16);
    if (sectors == 0) return -5;
    if (sectors > ATA_LBA28_LIMIT) sectors = ATA_LBA28_LIMIT;
    controller.block_device.info.present = true;
    controller.block_device.info.writable = true;
    controller.block_device.info.sectors = sectors;
    controller.block_device.info.name = ahci_disk_name;
    return 0;
}

static void lock_io(void) {
    while (__atomic_test_and_set(&controller.io_lock, __ATOMIC_ACQUIRE))
        __asm__ volatile("pause");
}

static void unlock_io(void) {
    __atomic_clear(&controller.io_lock, __ATOMIC_RELEASE);
}

static int ahci_transfer(void *context, uint64_t lba, uint32_t count,
                         void *buffer, bool write) {
    (void)context;
    if (!controller.active || !buffer || count == 0) return -22;
    if (lba >= controller.block_device.info.sectors ||
        (uint64_t)count > controller.block_device.info.sectors - lba) return -22;
    if ((uint64_t)count > AHCI_DMA_PAGES * (NPK_PAGE_SIZE / NPK_SECTOR_SIZE)) return -22;
    size_t total_bytes = (size_t)count * NPK_SECTOR_SIZE;
    lock_io();
    size_t copied = 0;
    for (size_t page_index = 0; page_index < AHCI_DMA_PAGES && copied < total_bytes; ++page_index) {
        size_t amount = total_bytes - copied;
        if (amount > NPK_PAGE_SIZE) amount = NPK_PAGE_SIZE;
        uint8_t *dma_buffer = (uint8_t *)phys_to_virt(controller.dma_pages[page_index]);
        if (write) memcpy(dma_buffer, (const uint8_t *)buffer + copied, amount);
        copied += amount;
    }
    int result = issue_command(write ? ATA_CMD_WRITE_DMA : ATA_CMD_READ_DMA,
                               lba, (uint16_t)count, write, total_bytes);
    if (result == 0 && !write) {
        copied = 0;
        for (size_t page_index = 0; page_index < AHCI_DMA_PAGES && copied < total_bytes; ++page_index) {
            size_t amount = total_bytes - copied;
            if (amount > NPK_PAGE_SIZE) amount = NPK_PAGE_SIZE;
            memcpy((uint8_t *)buffer + copied, phys_to_virt(controller.dma_pages[page_index]), amount);
            copied += amount;
        }
    }
    unlock_io();
    return result;
}

static int ahci_block_read(void *context, uint64_t lba, uint32_t count, void *buffer) {
    return ahci_transfer(context, lba, count, buffer, false);
}

static int ahci_block_write(void *context, uint64_t lba, uint32_t count, const void *buffer) {
    return ahci_transfer(context, lba, count, (void *)buffer, true);
}

static int ahci_block_flush(void *context) {
    (void)context;
    if (!controller.active) return -19;
    lock_io();
    int result = issue_command(ATA_CMD_FLUSH_CACHE, 0, 0, false, 0);
    unlock_io();
    return result;
}

static bool configure_port(uint8_t port_number) {
    uint32_t offset = AHCI_PORT_BASE + (uint32_t)port_number * AHCI_PORT_STRIDE;
    if (offset > controller.bar_size || controller.bar_size - offset < AHCI_PORT_STRIDE) return false;
    controller.port_number = port_number;
    controller.port = controller.mmio + offset;
    if (!stop_port() || !allocate_dma_resources()) return false;

    *(volatile uint32_t *)(controller.port + PORT_IE) = 0;
    *(volatile uint32_t *)(controller.port + PORT_CLB) = (uint32_t)controller.command_list_phys;
    *(volatile uint32_t *)(controller.port + PORT_CLBU) = (uint32_t)(controller.command_list_phys >> 32);
    *(volatile uint32_t *)(controller.port + PORT_FB) = (uint32_t)controller.fis_phys;
    *(volatile uint32_t *)(controller.port + PORT_FBU) = (uint32_t)(controller.fis_phys >> 32);
    *(volatile uint32_t *)(controller.port + PORT_IS) = UINT32_MAX;
    *(volatile uint32_t *)(controller.port + PORT_SERR) = UINT32_MAX;
    dma_barrier();
    if (!start_port()) return false;
    if (ahci_identify() != 0) return false;

    controller.block_device.read = ahci_block_read;
    controller.block_device.write = ahci_block_write;
    controller.block_device.flush = ahci_block_flush;
    controller.block_device.context = &controller;
    controller.active = true;
    if (block_register_primary(&controller.block_device, NPK_BLOCK_PRIORITY_AHCI) != 0) {
        controller.active = false;
        return false;
    }
    LOG_INFOF("ahci", "SATA disk port", port_number);
    LOG_INFOF("ahci", "SATA disk sectors", controller.block_device.info.sectors);
    return true;
}

static bool controller_handoff(void) {
    if ((mmio_read32(AHCI_CAP2) & AHCI_CAP2_BOH) == 0) return true;
    mmio_write32(AHCI_BOHC, AHCI_BOHC_OOS);
    return wait_mask(controller.mmio, AHCI_BOHC, AHCI_BOHC_BOS | AHCI_BOHC_BB, 0);
}

static const npk_pci_device_t *find_pci_function(uint8_t bus, uint8_t slot, uint8_t function) {
    for (size_t i = 0; i < pci_device_count(); ++i) {
        const npk_pci_device_t *device = pci_device_at(i);
        if (device && device->bus == bus && device->slot == slot && device->function == function)
            return device;
    }
    return NULL;
}

static bool start_controller(const npk_pci_device_t *pci_device) {
    npk_pci_bar_info_t bar;
    if (!pci_get_bar_info(pci_device, 5, &bar) || bar.is_io || !bar.base ||
        bar.size < AHCI_PORT_BASE + AHCI_PORT_STRIDE || bar.size > AHCI_MMIO_MAX) {
        log_message(LOG_WARN, "ahci", "ABAR is absent or outside supported MMIO bounds");
        return false;
    }
    controller.bus = pci_device->bus;
    controller.slot = pci_device->slot;
    controller.function = pci_device->function;
    controller.bar_size = bar.size;
    uint32_t command_status = pci_config_read32(controller.bus, controller.slot, controller.function, 0x04);
    controller.pci_command_original = (uint16_t)command_status;
    pci_config_write32(controller.bus, controller.slot, controller.function, 0x04,
                        (uint32_t)(controller.pci_command_original | (1U << 1) | (1U << 2)));
    controller.pci_command_modified = true;
    controller.mmio = (volatile uint8_t *)vmm_map_mmio(bar.base, (size_t)bar.size);
    if (!controller.mmio) return false;
    LOG_INFOF("ahci", "ABAR physical base", bar.base);
    LOG_INFOF("ahci", "ABAR size", bar.size);
    if (!controller_handoff()) {
        log_message(LOG_WARN, "ahci", "BIOS/OS ownership handoff timed out");
        return false;
    }

    uint32_t cap = mmio_read32(AHCI_CAP);
    uint32_t ports_implemented = mmio_read32(AHCI_PI);
    if (cap == UINT32_MAX || ports_implemented == UINT32_MAX) return false;
    controller.supports_64bit_dma = (cap & AHCI_CAP_S64A) != 0;
    uint32_t ghc = mmio_read32(AHCI_GHC);
    if (ghc == UINT32_MAX) return false;
    mmio_write32(AHCI_GHC, (ghc & ~AHCI_GHC_IE) | AHCI_GHC_AE);
    mmio_write32(AHCI_IS, UINT32_MAX);
    LOG_INFOF("ahci", "HBA version", mmio_read32(AHCI_VS));
    LOG_INFOF("ahci", "implemented ports", ports_implemented);

    uint32_t maximum_ports = (cap & 0x1fU) + 1U;
    if (maximum_ports > 32U) maximum_ports = 32U;
    for (uint32_t port_number = 0; port_number < maximum_ports; ++port_number) {
        if ((ports_implemented & (1U << port_number)) == 0) continue;
        uint32_t offset = AHCI_PORT_BASE + port_number * AHCI_PORT_STRIDE;
        if (offset > controller.bar_size || controller.bar_size - offset < AHCI_PORT_STRIDE) continue;
        volatile uint8_t *port = controller.mmio + offset;
        uint32_t ssts = *(volatile uint32_t *)(port + PORT_SSTS);
        uint32_t signature = *(volatile uint32_t *)(port + PORT_SIG);
        if ((ssts & 0x0fU) != 3U || ((ssts >> 8) & 0x0fU) != 1U || signature != SATA_SIG_ATA)
            continue;
        log_message(LOG_INFO, "ahci", "SATA ATA device detected");
        if (configure_port((uint8_t)port_number)) return true;
        if (!stop_port()) {
            controller.quarantined = true;
            log_message(LOG_ERROR, "ahci", "port stop failed; DMA memory quarantined");
            return false;
        }
        release_dma_resources();
        controller.port = NULL;
    }
    return false;
}

static int ahci_probe(npk_device_t *device) {
    if (!device || device->identity.bus != NPK_DEVICE_BUS_PCI) return -22;
    if (controller.active || controller.quarantined) return -16;
    uint8_t bus = (uint8_t)(device->identity.location >> 16);
    uint8_t slot = (uint8_t)(device->identity.location >> 8);
    uint8_t function = (uint8_t)device->identity.location;
    const npk_pci_device_t *pci_device = find_pci_function(bus, slot, function);
    if (!pci_device) return -19;
    if (start_controller(pci_device)) return 0;
    if (!controller.quarantined) {
        if (controller.pci_command_modified)
            pci_config_write32(bus, slot, function, 0x04, controller.pci_command_original);
        memset(&controller, 0, sizeof(controller));
    }
    return -5;
}

static const npk_device_id_t ahci_ids[] = {{
    .bus = NPK_DEVICE_BUS_PCI,
    .match_flags = NPK_DEVICE_MATCH_CLASS | NPK_DEVICE_MATCH_SUBCLASS |
                   NPK_DEVICE_MATCH_PROTOCOL,
    .class_code = AHCI_CLASS_MASS_STORAGE,
    .subclass = AHCI_SUBCLASS_SATA,
    .protocol = AHCI_PROGIF
}};

static const npk_device_driver_t ahci_driver = {
    .name = "ahci",
    .ids = ahci_ids,
    .id_count = sizeof(ahci_ids) / sizeof(ahci_ids[0]),
    .probe = ahci_probe
};

int ahci_register_driver(void) {
    if (controller.registered) return -17;
    int result = devmgr_register_driver(&ahci_driver);
    if (result == 0) controller.registered = true;
    return result;
}
