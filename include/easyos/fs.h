/*
 * EasyOs - FAT12/FAT16/FAT32 filesystem driver with format and write support.
 *
 * The driver mounts a block device (for example an ATA disk) and exposes a
 * tiny path-based API: list a directory, look up a file, read it into memory,
 * create directories and files, plus format a disk as bootable FAT16.
 * Both 8.3 names and VFAT long names are read; names that do not fit 8.3 are
 * created with VFAT long file name entries (and an 8.3 alias).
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

#define FS_MAX_NAME 64           /* 8.3 or VFAT long name buffer in fs_entry */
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
 * Format a whole disk with an MBR partition table (one active FAT16
 * partition starting at LBA 2048, i.e. 1 MiB) and mount the new volume.
 * label is written as the FAT volume label (NULL or "" means "EASYOS").
 * The device must be writable and use 512-byte sectors. Disks under about
 * 4 MiB are rejected; disks larger than the FAT16 limit (about 2 GiB with
 * 32 KiB clusters) use a partition covering the first ~2 GiB.
 * On success the formatted volume is mounted and true is returned.
 */
bool fs_format(struct block_device *device, const char *label);

/* Create one directory; the parent must already exist. */
bool fs_mkdir(const char *path);

/*
 * Create a file, or replace the contents of an existing file, with size
 * bytes from data (data may be NULL when size is 0). Names longer than 8.3
 * get VFAT long file name entries; "limine-bios.sys" works. Parent directory
 * must exist. Returns false on a read-only volume, full disk, or if path is
 * an existing directory.
 */
bool fs_write_file(const char *path, const void *data, size_t size);

/*
 * Probe the ATA disks and mount the first one that carries a FAT filesystem.
 * Returns false when there is no disk or no supported filesystem.
 */
bool fs_init(void);

/* Mount a specific block device. The device must stay valid while mounted.
 * A raw FAT volume at sector 0 is mounted directly; on an MBR disk with a
 * FAT partition (types 0x01/0x04/0x06/0x0B/0x0C/0x0E) the first such
 * partition is mounted through a partition wrapper (fs_device() reports it
 * as "<disk>p1"). */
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

/* True when no device is mounted or the mounted device has no write hook. */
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
