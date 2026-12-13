#include <npk/block.h>
#include <npk/log.h>
#include <npk/string.h>

static npk_block_device_t primary_device;
static unsigned primary_priority;

void block_storage_init(void) {
    memset(&primary_device, 0, sizeof(primary_device));
    primary_priority = 0;
}

int block_register_primary(const npk_block_device_t *device, unsigned priority) {
    if (!device || !device->info.present || !device->info.sectors || !device->read ||
        !device->info.name || priority == 0 ||
        (device->info.writable && (!device->write || !device->flush))) return -22;
    if (primary_device.info.present && priority <= primary_priority) return -16;
    primary_device = *device;
    primary_priority = priority;
    log_message(LOG_INFO, "block", "primary block device selected");
    log_message(LOG_INFO, "block", primary_device.info.name);
    LOG_INFOF("block", "primary sector count", primary_device.info.sectors);
    return 0;
}

const npk_block_device_t *block_primary_device(void) {
    return primary_device.info.present ? &primary_device : NULL;
}

const npk_block_info_t *block_primary_info(void) {
    return primary_device.info.present ? &primary_device.info : NULL;
}

static int validate_request(uint64_t lba, uint32_t count, const void *buffer) {
    if (!primary_device.info.present) return -19;
    if (count == 0) return 0;
    if (!buffer || lba >= primary_device.info.sectors ||
        (uint64_t)count > primary_device.info.sectors - lba) return -22;
    if (count > NPK_BLOCK_MAX_TRANSFER_SECTORS) return -22;
    return 1;
}

int block_read_sectors(uint64_t lba, uint32_t count, void *buffer) {
    int valid = validate_request(lba, count, buffer);
    if (valid <= 0) return valid;
    return primary_device.read(primary_device.context, lba, count, buffer);
}

int block_write_sectors(uint64_t lba, uint32_t count, const void *buffer) {
    int valid = validate_request(lba, count, buffer);
    if (valid <= 0) return valid;
    if (!primary_device.info.writable || !primary_device.write) return -30;
    return primary_device.write(primary_device.context, lba, count, buffer);
}

int block_flush(void) {
    if (!primary_device.info.present) return -19;
    if (!primary_device.info.writable) return 0;
    if (!primary_device.flush) return -95;
    return primary_device.flush(primary_device.context);
}
