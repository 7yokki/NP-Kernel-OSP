#ifndef NPK_BLOCK_H
#define NPK_BLOCK_H

#include "types.h"

#define NPK_SECTOR_SIZE 512U
#define NPK_BLOCK_MAX_TRANSFER_SECTORS 128U
#define NPK_BLOCK_PRIORITY_ATA_PIO 10U
#define NPK_BLOCK_PRIORITY_AHCI 20U

typedef struct {
    bool present;
    bool writable;
    uint64_t sectors;
} ata_device_info_t;

typedef struct {
    bool present;
    bool writable;
    uint64_t sectors;
    const char *name;
} npk_block_info_t;

typedef int (*npk_block_read_fn)(void *context, uint64_t lba, uint32_t count, void *buffer);
typedef int (*npk_block_write_fn)(void *context, uint64_t lba, uint32_t count, const void *buffer);
typedef int (*npk_block_flush_fn)(void *context);

typedef struct {
    npk_block_info_t info;
    npk_block_read_fn read;
    npk_block_write_fn write;
    npk_block_flush_fn flush;
    void *context;
} npk_block_device_t;

void block_storage_init(void);
int block_register_primary(const npk_block_device_t *device, unsigned priority);
const npk_block_device_t *block_primary_device(void);
const npk_block_info_t *block_primary_info(void);
int block_read_sectors(uint64_t lba, uint32_t count, void *buffer);
int block_write_sectors(uint64_t lba, uint32_t count, const void *buffer);
int block_flush(void);

void ata_init(void);
const ata_device_info_t *ata_primary_info(void);
int ata_read_sectors(uint64_t lba, uint32_t count, void *buffer);
int ata_write_sectors(uint64_t lba, uint32_t count, const void *buffer);
int ata_flush_cache(void);

#endif
