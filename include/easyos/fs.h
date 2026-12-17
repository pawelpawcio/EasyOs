/*
 * easyOs - read-only FAT12/FAT16/FAT32 filesystem.
 *
 * The driver mounts a block device (for example an ATA disk) and exposes a
 * tiny path-based API: list a directory, look up a file, read it into memory.
 * File names use the classic 8.3 format; long file names (VFAT LFN entries)
 * are skipped, so "README.TXT" is visible but "long file name.txt" is not.
 *
 * No heap is used: the caller supplies the entry array and the file buffer.
 */
#ifndef EASYOS_FS_H
#define EASYOS_FS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <easyos/block.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FS_MAX_NAME 64
#define FS_MAX_PATH 256

#define FS_ATTR_READ_ONLY 0x01u
#define FS_ATTR_HIDDEN    0x02u
#define FS_ATTR_SYSTEM    0x04u
#define FS_ATTR_VOLUME_ID 0x08u
#define FS_ATTR_DIRECTORY 0x10u
#define FS_ATTR_ARCHIVE   0x20u

struct fs_entry {
    char name[FS_MAX_NAME];   /* 8.3 name as stored, usually uppercase */
    uint32_t size;            /* file size in bytes (0 for directories) */
    uint32_t first_cluster;   /* first cluster of the file/directory */
    uint8_t attributes;       /* FS_ATTR_* bits */
    bool is_dir;
};

/*
 * Probe the ATA disks and mount the first one that carries a FAT filesystem.
 * Returns false when there is no disk or no supported filesystem.
 */
bool fs_init(void);

/* Mount a specific block device. The device must stay valid while mounted. */
bool fs_mount(struct block_device *device);

void fs_unmount(void);
bool fs_is_mounted(void);

/* Mounted block device, or NULL when no filesystem is mounted. */
struct block_device *fs_device(void);

/* "FAT12", "FAT16", "FAT32" or "none". */
const char *fs_type(void);

uint32_t fs_sector_size(void);
uint64_t fs_total_bytes(void);

/*
 * Count free clusters and return the free space in bytes. This walks the FAT,
 * so on very large volumes it can take a moment; returns 0 on error.
 */
uint64_t fs_free_bytes(void);

bool fs_is_read_only(void);

/*
 * Look up a path relative to the volume root. Separators may be '/' or '\\'
 * and matching is case-insensitive. "/" or "" refers to the root directory.
 */
bool fs_stat(const char *path, struct fs_entry *entry);
bool fs_exists(const char *path);

/*
 * List a directory. Returns the total number of entries found (which may be
 * larger than max_entries) or -1 when the path is missing or not a directory.
 * Up to max_entries entries are written to the caller's array.
 */
int fs_list(const char *path, struct fs_entry *entries, int max_entries);

/*
 * Read a whole file into buffer. On success *out_size is the file size and
 * true is returned. When the file does not fit, the first capacity bytes are
 * copied, *out_size is set to the full file size and false is returned.
 */
bool fs_read_file(const char *path, void *buffer, size_t capacity,
                  size_t *out_size);

/* File size in bytes, or -1 when the path is missing or is a directory. */
long long fs_file_size(const char *path);

#ifdef __cplusplus
}
#endif

#endif /* EASYOS_FS_H */
