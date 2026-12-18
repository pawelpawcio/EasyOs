/* easyOs - generic block device interface used by filesystem drivers. */
#ifndef EASYOS_BLOCK_H
#define EASYOS_BLOCK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct block_device;

/*
 * Read count sectors starting at lba into buffer. Returns true on success.
 * lba is relative to the start of the device and sectors are device->sector_size
 * bytes each (512 for the ATA driver).
 */
typedef bool (*block_read_fn)(struct block_device *device, uint64_t lba,
                              uint32_t count, void *buffer);

/* Optional write hook. NULL means the device is read-only. */
typedef bool (*block_write_fn)(struct block_device *device, uint64_t lba,
                               uint32_t count, const void *buffer);

/* Optional cache flush hook. NULL means writes need no explicit flush. */
typedef bool (*block_flush_fn)(struct block_device *device);

struct block_device {
    const char *name;          /* short name such as "ata0" */
    uint32_t sector_size;      /* bytes per sector, 512 for ATA */
    uint64_t sector_count;     /* total addressable sectors */
    block_read_fn read;
    block_write_fn write;      /* NULL for read-only devices */
    block_flush_fn flush;      /* optional, may be NULL */
    void *context;             /* driver-private data */
};

/* Bounds-checked wrappers around device->read / device->write. */
bool block_read(struct block_device *device, uint64_t lba, uint32_t count,
                void *buffer);
bool block_write(struct block_device *device, uint64_t lba, uint32_t count,
                 const void *buffer);

/* Flush cached writes to the device; true when nothing needs flushing. */
bool block_flush(struct block_device *device);

bool block_is_read_only(const struct block_device *device);
uint64_t block_size_bytes(const struct block_device *device);

#ifdef __cplusplus
}
#endif

#endif /* EASYOS_BLOCK_H */
