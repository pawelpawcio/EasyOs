/* easyOs - generic block device helpers. */
#include <easyos/block.h>

bool block_read(struct block_device *device, uint64_t lba, uint32_t count,
                void *buffer) {
    if (device == NULL || device->read == NULL) {
        return false;
    }
    if (count == 0) {
        return true;
    }
    if (buffer == NULL) {
        return false;
    }
    if (lba >= device->sector_count || (uint64_t)count > device->sector_count - lba) {
        return false;
    }
    return device->read(device, lba, count, buffer);
}

bool block_write(struct block_device *device, uint64_t lba, uint32_t count,
                 const void *buffer) {
    if (device == NULL || device->write == NULL) {
        return false;
    }
    if (count == 0) {
        return true;
    }
    if (buffer == NULL) {
        return false;
    }
    if (lba >= device->sector_count || (uint64_t)count > device->sector_count - lba) {
        return false;
    }
    return device->write(device, lba, count, buffer);
}

bool block_flush(struct block_device *device) {
    if (device == NULL) {
        return false;
    }
    if (device->flush == NULL) {
        return true;
    }
    return device->flush(device);
}

bool block_is_read_only(const struct block_device *device) {
    return device == NULL || device->write == NULL;
}

uint64_t block_size_bytes(const struct block_device *device) {
    if (device == NULL) {
        return 0;
    }
    return device->sector_count * (uint64_t)device->sector_size;
}
