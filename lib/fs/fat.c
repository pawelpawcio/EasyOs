/*
 * EasyOs - FAT12/FAT16/FAT32 filesystem driver with format and write support.
 *
 * The driver mounts a block device (for example an ATA disk) and exposes a
 * tiny path-based API: list a directory, look up a file, read it into memory,
 * create directories and files, and format a disk as bootable FAT16.
 * Short 8.3 names and VFAT long file name (LFN) entries are both read; names
 * that do not fit 8.3 are created with LFN entries (and an 8.3 alias).
 *
 * fs_format() creates an MBR partition table with two FAT16 partitions: a
 * small active boot partition at LBA 2048 (16 MiB, for the kernel and the
 * Limine files) and a data partition covering the rest of the disk; it
 * mounts the data partition. Disks too small for the split (under about
 * 21 MiB) keep the old single-partition layout. fs_mount() prefers the
 * data partition (the second FAT one on a disk) so ordinary file operations
 * never touch the boot volume; fs_mount_boot() mounts the boot partition
 * for easyos_install(). Partitions are mounted through a partition wrapper
 * device.
 *
 * No heap is used: the caller supplies the entry array and the file buffer,
 * and the driver keeps a few small static sector buffers and caches.
 */
#include <easyos/fs.h>
#include <easyos/ata.h>
#include <easyos/block.h>
#include <easyos/string.h>

#define FAT_SECTOR_SIZE 512u

#define FORMAT_PARTITION_LBA     2048u
#define FORMAT_RESERVED_SECTORS  1u
#define FORMAT_FAT_COUNT         2u
#define FORMAT_ROOT_ENTRIES      512u
#define FORMAT_ROOT_SECTORS      32u
#define FORMAT_MIN_DISK_SECTORS  8192u
#define FAT16_MIN_CLUSTERS       4085u
#define FAT16_MAX_CLUSTERS       65524u

/* Split layout: a 16 MiB boot partition at LBA 2048 plus a data partition
 * covering the rest of the disk. Disks below FORMAT_SPLIT_MIN_SECTORS keep
 * the old single-partition layout. */
#define FORMAT_BOOT_PART_SECTORS  32768u
#define FORMAT_DATA_MIN_SECTORS   8192u
#define FORMAT_SPLIT_MIN_SECTORS  (FORMAT_PARTITION_LBA + FORMAT_BOOT_PART_SECTORS \
                                   + FORMAT_DATA_MIN_SECTORS)

#define LFN_MAX_CHUNKS           20u
#define LFN_MAX_CHARS            255u

static struct block_device *g_device;
static bool g_mounted;
static uint8_t g_type;              /* 12, 16 or 32 */
static uint8_t g_sectors_per_cluster;
static uint32_t g_fat_start;        /* first sector of the first FAT */
static uint32_t g_fat_size;         /* sectors per FAT */
static uint8_t g_fat_count;         /* number of FAT copies */
static uint32_t g_root_start;       /* first sector of the FAT12/16 root dir */
static uint32_t g_root_entries;
static uint32_t g_root_cluster;     /* FAT32 root directory cluster */
static uint32_t g_first_data;       /* first data sector */
static uint32_t g_cluster_count;
static uint32_t g_cluster_size;     /* bytes per cluster */
static uint32_t g_total_sectors;
static uint32_t g_alloc_hint;

static uint8_t g_fat_cache[FAT_SECTOR_SIZE];
static uint32_t g_fat_cache_lba;
static bool g_fat_cache_valid;
static uint8_t g_dir_cache[FAT_SECTOR_SIZE];
static uint32_t g_dir_cache_lba;
static bool g_dir_cache_valid;

struct partition_device {
    struct block_device device;
    struct block_device *parent;
    uint64_t start_lba;
};

static struct partition_device g_partition;
static char g_partition_name[32];

static uint16_t rd16(const uint8_t *data) {
    return (uint16_t)((uint16_t)data[0] | ((uint16_t)data[1] << 8));
}

static uint32_t rd32(const uint8_t *data) {
    return (uint32_t)data[0]
         | ((uint32_t)data[1] << 8)
         | ((uint32_t)data[2] << 16)
         | ((uint32_t)data[3] << 24);
}

static void wr16(uint8_t *data, uint16_t value) {
    data[0] = (uint8_t)(value & 0xFFu);
    data[1] = (uint8_t)(value >> 8);
}

static void wr32(uint8_t *data, uint32_t value) {
    data[0] = (uint8_t)(value & 0xFFu);
    data[1] = (uint8_t)((value >> 8) & 0xFFu);
    data[2] = (uint8_t)((value >> 16) & 0xFFu);
    data[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static char ascii_lower(char character) {
    if (character >= 'A' && character <= 'Z') {
        return (char)(character - 'A' + 'a');
    }
    return character;
}

static void invalidate_caches(void) {
    g_fat_cache_valid = false;
    g_dir_cache_valid = false;
}

/* ---- Partition wrapper device -------------------------------------------- */

static bool partition_read(struct block_device *device, uint64_t lba,
                           uint32_t count, void *buffer) {
    if (device == NULL || device->context == NULL) {
        return false;
    }
    struct partition_device *part = (struct partition_device *)device->context;
    return block_read(part->parent, part->start_lba + lba, count, buffer);
}

static bool partition_write(struct block_device *device, uint64_t lba,
                            uint32_t count, const void *buffer) {
    if (device == NULL || device->context == NULL) {
        return false;
    }
    struct partition_device *part = (struct partition_device *)device->context;
    if (part->parent == NULL || part->parent->write == NULL) {
        return false;
    }
    return block_write(part->parent, part->start_lba + lba, count, buffer);
}

static bool partition_flush(struct block_device *device) {
    if (device == NULL || device->context == NULL) {
        return false;
    }
    struct partition_device *part = (struct partition_device *)device->context;
    return block_flush(part->parent);
}

static void setup_partition(struct block_device *parent, uint64_t start_lba,
                            uint64_t sector_count, uint32_t index) {
    memset(&g_partition, 0, sizeof(g_partition));
    const char *name = (parent != NULL && parent->name != NULL) ? parent->name : "disk";
    size_t length = 0;
    while (name[length] != '\0' && length < 24u) {
        g_partition_name[length] = name[length];
        length++;
    }
    g_partition_name[length++] = 'p';
    g_partition_name[length++] = (char)('1' + (char)(index % 9u));
    g_partition_name[length] = '\0';

    g_partition.parent = parent;
    g_partition.start_lba = start_lba;
    g_partition.device.name = g_partition_name;
    g_partition.device.sector_size = FAT_SECTOR_SIZE;
    g_partition.device.sector_count = sector_count;
    g_partition.device.read = partition_read;
    g_partition.device.write = (parent != NULL && parent->write != NULL)
                                   ? partition_write : NULL;
    g_partition.device.flush = (parent != NULL) ? partition_flush : NULL;
    g_partition.device.context = &g_partition;
}

/* ---- Sector and FAT primitives ------------------------------------------- */

static bool fat_read_sector(uint32_t lba) {
    if (g_fat_cache_valid && g_fat_cache_lba == lba) {
        return true;
    }
    if (!block_read(g_device, lba, 1, g_fat_cache)) {
        return false;
    }
    g_fat_cache_lba = lba;
    g_fat_cache_valid = true;
    return true;
}

static bool dir_read_sector(uint32_t lba) {
    if (g_dir_cache_valid && g_dir_cache_lba == lba) {
        return true;
    }
    if (!block_read(g_device, lba, 1, g_dir_cache)) {
        return false;
    }
    g_dir_cache_lba = lba;
    g_dir_cache_valid = true;
    return true;
}

static bool fat_read_byte(uint32_t offset, uint8_t *value) {
    uint32_t lba = g_fat_start + offset / FAT_SECTOR_SIZE;
    if (!fat_read_sector(lba)) {
        return false;
    }
    *value = g_fat_cache[offset % FAT_SECTOR_SIZE];
    return true;
}

/* Raw FAT entry, including the end-of-chain and free markers. */
static bool fat_read_entry(uint32_t cluster, uint32_t *value) {
    if (cluster < 2 || cluster >= g_cluster_count + 2u) {
        return false;
    }

    if (g_type == 12) {
        uint32_t offset = cluster + (cluster / 2u);
        uint8_t first = 0;
        uint8_t second = 0;
        if (!fat_read_byte(offset, &first) || !fat_read_byte(offset + 1u, &second)) {
            return false;
        }
        if ((cluster & 1u) != 0) {
            *value = ((uint32_t)(first >> 4) | ((uint32_t)second << 4)) & 0x0FFFu;
        } else {
            *value = ((uint32_t)first | (((uint32_t)second & 0x0Fu) << 8)) & 0x0FFFu;
        }
        return true;
    }

    if (g_type == 16) {
        uint32_t offset = cluster * 2u;
        uint8_t low = 0;
        uint8_t high = 0;
        if (!fat_read_byte(offset, &low) || !fat_read_byte(offset + 1u, &high)) {
            return false;
        }
        *value = (uint32_t)low | ((uint32_t)high << 8);
        return true;
    }

    uint32_t offset = cluster * 4u;
    uint32_t raw = 0;
    for (uint32_t i = 0; i < 4u; i++) {
        uint8_t byte = 0;
        if (!fat_read_byte(offset + i, &byte)) {
            return false;
        }
        raw |= (uint32_t)byte << (8u * i);
    }
    *value = raw & 0x0FFFFFFFu;
    return true;
}

/* Follow one link of the cluster chain; *next is 0 at the end of the chain. */
static bool fat_next(uint32_t cluster, uint32_t *next) {
    uint32_t value = 0;
    if (!fat_read_entry(cluster, &value)) {
        return false;
    }

    uint32_t end = (g_type == 12) ? 0x0FF8u : (g_type == 16 ? 0xFFF8u : 0x0FFFFFF8u);
    uint32_t bad = (g_type == 12) ? 0x0FF7u : (g_type == 16 ? 0xFFF7u : 0x0FFFFFF7u);
    if (value >= end || value == bad || value < 2) {
        *next = 0;
        return true;
    }
    *next = value;
    return true;
}

static uint32_t cluster_lba(uint32_t cluster) {
    return g_first_data + (cluster - 2u) * g_sectors_per_cluster;
}

/* ---- Mount / BPB parsing -------------------------------------------------- */

struct volume_geometry {
    uint8_t type;
    uint8_t sectors_per_cluster;
    uint8_t fat_count;
    uint32_t fat_start;
    uint32_t fat_size;
    uint32_t root_start;
    uint32_t root_entries;
    uint32_t root_sectors;
    uint32_t root_cluster;
    uint32_t first_data;
    uint32_t cluster_count;
    uint32_t cluster_size;
    uint32_t total_sectors;
};

static bool parse_bpb(const uint8_t boot[FAT_SECTOR_SIZE],
                      const struct block_device *device,
                      struct volume_geometry *geometry) {
    if (boot[510] != 0x55 || boot[511] != 0xAA) {
        return false;
    }

    uint16_t bytes_per_sector = rd16(boot + 11);
    uint8_t sectors_per_cluster = boot[13];
    uint16_t reserved_sectors = rd16(boot + 14);
    uint8_t fat_count = boot[16];
    uint16_t root_entries = rd16(boot + 17);
    uint16_t total16 = rd16(boot + 19);
    uint16_t fat16 = rd16(boot + 22);
    uint32_t total32 = rd32(boot + 32);
    uint32_t fat32 = rd32(boot + 36);

    if (bytes_per_sector != FAT_SECTOR_SIZE) {
        return false;
    }
    if (sectors_per_cluster == 0
     || (sectors_per_cluster & (sectors_per_cluster - 1u)) != 0) {
        return false;
    }
    if (reserved_sectors == 0 || fat_count == 0) {
        return false;
    }

    uint32_t total = (total16 != 0) ? total16 : total32;
    uint32_t fat_size = (fat16 != 0) ? fat16 : fat32;
    if (total == 0 || fat_size == 0) {
        return false;
    }
    if ((uint64_t)total > device->sector_count) {
        return false;
    }

    uint32_t root_sectors =
        ((uint32_t)root_entries * 32u + FAT_SECTOR_SIZE - 1u) / FAT_SECTOR_SIZE;
    uint64_t first_data = (uint64_t)reserved_sectors
                        + (uint64_t)fat_count * fat_size
                        + root_sectors;
    if (first_data >= total) {
        return false;
    }
    uint64_t clusters64 = ((uint64_t)total - first_data) / sectors_per_cluster;
    if (clusters64 < 1 || clusters64 > 0xFFFFFFFFu) {
        return false;
    }
    uint32_t clusters = (uint32_t)clusters64;

    uint8_t type;
    if (fat16 == 0 && fat32 != 0) {
        type = 32;
    } else if (clusters < 4085u) {
        type = 12;
    } else if (clusters < 65525u) {
        type = 16;
    } else {
        type = 32;
    }

    if (type == 32 && fat16 != 0) {
        return false; /* inconsistent BPB */
    }
    if (type != 32 && root_entries == 0) {
        return false;
    }

    uint32_t root_cluster = 0;
    if (type == 32) {
        root_cluster = rd32(boot + 44);
        if (root_cluster < 2 || root_cluster >= clusters + 2u) {
            return false;
        }
    }

    uint64_t fat_bytes = (uint64_t)fat_size * FAT_SECTOR_SIZE;
    uint64_t fat_entries = (type == 12)
        ? (fat_bytes * 2u / 3u)
        : (fat_bytes / (type == 16 ? 2u : 4u));
    if (fat_entries < (uint64_t)clusters + 2u) {
        return false;
    }

    geometry->type = type;
    geometry->sectors_per_cluster = sectors_per_cluster;
    geometry->fat_count = fat_count;
    geometry->fat_start = reserved_sectors;
    geometry->fat_size = fat_size;
    geometry->root_start = (uint32_t)((uint64_t)reserved_sectors
                                      + (uint64_t)fat_count * fat_size);
    geometry->root_entries = root_entries;
    geometry->root_sectors = root_sectors;
    geometry->root_cluster = root_cluster;
    geometry->first_data = (uint32_t)first_data;
    geometry->cluster_count = clusters;
    geometry->cluster_size = (uint32_t)sectors_per_cluster * FAT_SECTOR_SIZE;
    geometry->total_sectors = total;
    return true;
}

static void apply_geometry(const struct volume_geometry *geometry) {
    g_type = geometry->type;
    g_sectors_per_cluster = geometry->sectors_per_cluster;
    g_fat_start = geometry->fat_start;
    g_fat_size = geometry->fat_size;
    g_fat_count = geometry->fat_count;
    g_root_start = geometry->root_start;
    g_root_entries = geometry->root_entries;
    g_root_cluster = geometry->root_cluster;
    g_first_data = geometry->first_data;
    g_cluster_count = geometry->cluster_count;
    g_cluster_size = geometry->cluster_size;
    g_total_sectors = geometry->total_sectors;
    g_alloc_hint = 2;
    invalidate_caches();
}

static bool is_fat_partition_type(uint8_t type) {
    return type == 0x01u || type == 0x04u || type == 0x06u
        || type == 0x0Bu || type == 0x0Cu || type == 0x0Eu;
}

/* ---- Directory iteration and VFAT long names ----------------------------- */

struct dir_iter {
    bool fixed_root;   /* FAT12/16 root directory is a fixed area, not a chain */
    uint32_t cluster;
    uint32_t offset;   /* byte offset inside the root area or current cluster */
};

static void dir_open(struct dir_iter *iter, uint32_t cluster, bool fixed_root) {
    iter->fixed_root = fixed_root;
    iter->cluster = cluster;
    iter->offset = 0;
}

static bool dir_next(struct dir_iter *iter, uint8_t entry[32]) {
    uint32_t lba;
    uint32_t offset;

    if (iter->fixed_root) {
        if ((uint64_t)iter->offset >= (uint64_t)g_root_entries * 32u) {
            return false;
        }
        lba = g_root_start + iter->offset / FAT_SECTOR_SIZE;
        offset = iter->offset % FAT_SECTOR_SIZE;
    } else {
        if (iter->cluster < 2) {
            return false;
        }
        if (iter->offset >= g_cluster_size) {
            uint32_t next = 0;
            if (!fat_next(iter->cluster, &next)) {
                return false;
            }
            if (next == 0) {
                return false;
            }
            iter->cluster = next;
            iter->offset = 0;
        }
        lba = cluster_lba(iter->cluster) + iter->offset / FAT_SECTOR_SIZE;
        offset = iter->offset % FAT_SECTOR_SIZE;
    }

    if (!dir_read_sector(lba)) {
        return false;
    }
    memcpy(entry, &g_dir_cache[offset], 32);
    iter->offset += 32u;
    return true;
}

static bool entry_is_lfn(const uint8_t entry[32]) {
    return (entry[11] & 0x3Fu) == 0x0Fu;
}

static bool entry_is_usable(const uint8_t entry[32]) {
    if (entry[0] == 0x00 || entry[0] == 0xE5) {
        return false; /* end of directory or deleted entry */
    }
    if (entry_is_lfn(entry)) {
        return false;
    }
    if ((entry[11] & FS_ATTR_VOLUME_ID) != 0) {
        return false;
    }
    return true;
}

static bool entry_is_dot(const uint8_t entry[32]) {
    if (entry[0] != '.') {
        return false;
    }
    if (entry[1] == ' ') {
        return true; /* "." */
    }
    return entry[1] == '.' && entry[2] == ' ';
}

static void format_name(const uint8_t entry[32], char *out, size_t capacity) {
    char name[13];
    size_t length = 0;

    for (size_t i = 0; i < 8; i++) {
        char character = (char)entry[i];
        if (i == 0 && (uint8_t)character == 0x05u) {
            character = (char)0xE5;
        }
        if (character == ' ') {
            break;
        }
        name[length++] = character;
    }

    char extension[4];
    size_t extension_length = 0;
    for (size_t i = 0; i < 3; i++) {
        char character = (char)entry[8 + i];
        if (character == ' ') {
            break;
        }
        extension[extension_length++] = character;
    }
    extension[extension_length] = '\0';

    if (extension_length > 0) {
        name[length++] = '.';
        for (size_t i = 0; i < extension_length; i++) {
            name[length++] = extension[i];
        }
    }
    name[length] = '\0';

    if (capacity == 0) {
        return;
    }
    size_t copy = length;
    if (copy >= capacity) {
        copy = capacity - 1u;
    }
    for (size_t i = 0; i < copy; i++) {
        out[i] = name[i];
    }
    out[copy] = '\0';
}

static uint8_t lfn_checksum(const uint8_t short_name[11]) {
    uint8_t sum = 0;
    for (size_t i = 0; i < 11; i++) {
        sum = (uint8_t)(((sum & 1u) ? 0x80u : 0u) + (sum >> 1) + short_name[i]);
    }
    return sum;
}

struct lfn_builder {
    uint16_t chars[LFN_MAX_CHUNKS * 13u];
    uint32_t present_mask;
    uint32_t start_index;
    uint8_t total;
    uint8_t expected;
    uint8_t checksum;
    bool active;
};

static void lfn_reset(struct lfn_builder *builder) {
    builder->present_mask = 0;
    builder->start_index = 0;
    builder->total = 0;
    builder->expected = 0;
    builder->checksum = 0;
    builder->active = false;
}

static bool lfn_feed(struct lfn_builder *builder, const uint8_t raw[32],
                     uint32_t index) {
    uint8_t order = raw[0];
    if ((order & 0x80u) != 0) {
        lfn_reset(builder);
        return false;
    }
    uint8_t sequence = order & 0x1Fu;
    bool last = (order & 0x40u) != 0;
    if (sequence == 0 || sequence > LFN_MAX_CHUNKS) {
        lfn_reset(builder);
        return false;
    }
    if (last) {
        lfn_reset(builder);
        builder->start_index = index;
        builder->total = sequence;
        builder->expected = sequence;
        builder->checksum = raw[13];
        builder->active = true;
    }
    if (!builder->active || sequence != builder->expected) {
        lfn_reset(builder);
        return false;
    }
    if (raw[13] != builder->checksum) {
        lfn_reset(builder);
        return false;
    }

    uint32_t base = (uint32_t)(sequence - 1u) * 13u;
    for (uint32_t i = 0; i < 5u; i++) {
        builder->chars[base + i] = rd16(raw + 1u + i * 2u);
    }
    for (uint32_t i = 0; i < 6u; i++) {
        builder->chars[base + 5u + i] = rd16(raw + 14u + i * 2u);
    }
    builder->chars[base + 11u] = rd16(raw + 28u);
    builder->chars[base + 12u] = rd16(raw + 30u);
    builder->present_mask |= 1u << (sequence - 1u);
    builder->expected = (uint8_t)(sequence - 1u);
    return true;
}

static bool lfn_finish(const struct lfn_builder *builder,
                       const uint8_t short_entry[32], char *out,
                       size_t capacity) {
    if (!builder->active || builder->total == 0 || builder->expected != 0) {
        return false;
    }
    uint32_t wanted_mask = (1u << builder->total) - 1u;
    if (builder->present_mask != wanted_mask) {
        return false;
    }
    if (builder->checksum != lfn_checksum(short_entry)) {
        return false;
    }

    size_t length = 0;
    bool ended = false;
    for (uint32_t chunk = 0; chunk < builder->total && !ended; chunk++) {
        for (uint32_t i = 0; i < 13u; i++) {
            uint16_t code = builder->chars[chunk * 13u + i];
            if (code == 0x0000u || code == 0xFFFFu) {
                ended = true;
                break;
            }
            if (length >= LFN_MAX_CHARS || length + 1u >= capacity) {
                return false;
            }
            out[length++] = (code >= 0x20u && code <= 0x7Eu)
                                ? (char)code : '?';
        }
    }
    if (length == 0) {
        return false;
    }
    out[length] = '\0';
    return true;
}

static void fill_entry(const uint8_t raw[32], const char *long_name,
                       struct fs_entry *entry) {
    memset(entry, 0, sizeof(*entry));
    if (long_name != NULL && long_name[0] != '\0') {
        size_t limit = sizeof(entry->name) - 1u;
        size_t i = 0;
        while (long_name[i] != '\0' && i < limit) {
            entry->name[i] = long_name[i];
            i++;
        }
        entry->name[i] = '\0';
    } else {
        format_name(raw, entry->name, sizeof(entry->name));
    }
    entry->attributes = raw[11];
    entry->is_dir = (raw[11] & FS_ATTR_DIRECTORY) != 0;
    entry->first_cluster = ((uint32_t)rd16(raw + 20) << 16) | rd16(raw + 26);
    entry->size = entry->is_dir ? 0 : rd32(raw + 28);
}

/* Turn "readme.txt" into the 11-byte on-disk name "README  TXT". */
static bool parse_83(const char *text, size_t length, char out[11]) {
    memset(out, ' ', 11);
    if (length == 0 || length > 12) {
        return false;
    }

    size_t base = 0;
    size_t extension = 0;
    bool in_extension = false;

    for (size_t i = 0; i < length; i++) {
        char character = text[i];
        if (character == '.') {
            if (in_extension) {
                return false;
            }
            in_extension = true;
            continue;
        }
        if (character >= 'a' && character <= 'z') {
            character = (char)(character - 'a' + 'A');
        }
        if ((unsigned char)character < 0x21u || (unsigned char)character > 0x7Eu) {
            return false;
        }
        if (in_extension) {
            if (extension >= 3) {
                return false;
            }
            out[8 + extension++] = character;
        } else {
            if (base >= 8) {
                return false;
            }
            out[base++] = character;
        }
    }
    return base > 0;
}

static bool component_equals_ci(const char *stored, const char *name,
                                 size_t length) {
    for (size_t i = 0; i < length; i++) {
        if (stored[i] == '\0') {
            return false;
        }
        if (ascii_lower(stored[i]) != ascii_lower(name[i])) {
            return false;
        }
    }
    return stored[length] == '\0';
}

struct dir_match {
    struct fs_entry entry;
    uint32_t entry_index;   /* slot of the 8.3 entry */
    uint32_t start_index;   /* first slot of the entry (LFN start if any) */
    bool has_long;
};

static bool find_in_dir(uint32_t cluster, bool fixed, const char *name,
                        size_t length, struct dir_match *match) {
    char wanted[11];
    bool can_short = parse_83(name, length, wanted);

    struct dir_iter iter;
    dir_open(&iter, cluster, fixed);
    struct lfn_builder lfn;
    lfn_reset(&lfn);

    uint8_t raw[32];
    uint32_t index = 0;
    while (dir_next(&iter, raw)) {
        uint32_t current = index++;
        if (raw[0] == 0x00) {
            break;
        }
        if (raw[0] == 0xE5) {
            lfn_reset(&lfn);
            continue;
        }
        if (entry_is_lfn(raw)) {
            (void)lfn_feed(&lfn, raw, current);
            continue;
        }
        if ((raw[11] & FS_ATTR_VOLUME_ID) != 0) {
            lfn_reset(&lfn);
            continue;
        }

        char long_name[LFN_MAX_CHARS + 1u];
        bool has_long = lfn_finish(&lfn, raw, long_name, sizeof(long_name));

        bool match_short = false;
        if (can_short) {
            match_short = true;
            for (size_t i = 0; i < 11; i++) {
                uint8_t stored = raw[i];
                if (i == 0 && stored == 0x05u) {
                    stored = 0xE5u;
                }
                if (stored != (uint8_t)wanted[i]) {
                    match_short = false;
                    break;
                }
            }
        }
        bool match_long = has_long && component_equals_ci(long_name, name, length);

        if (match_short || match_long) {
            if (match != NULL) {
                memset(match, 0, sizeof(*match));
                fill_entry(raw, has_long ? long_name : NULL, &match->entry);
                match->entry_index = current;
                match->start_index = has_long ? lfn.start_index : current;
                match->has_long = has_long;
            }
            lfn_reset(&lfn);
            return true;
        }
        lfn_reset(&lfn);
    }
    return false;
}

/* ---- Path resolution ------------------------------------------------------ */

static const char *skip_separators(const char *path) {
    while (*path == '/' || *path == '\\') {
        path++;
    }
    return path;
}

static size_t component_length(const char *path) {
    size_t length = 0;
    while (path[length] != '\0' && path[length] != '/' && path[length] != '\\') {
        length++;
    }
    return length;
}

static bool resolve(const char *path, struct fs_entry *out) {
    if (!g_mounted || path == NULL || out == NULL) {
        return false;
    }

    path = skip_separators(path);
    if (*path == '\0') {
        memset(out, 0, sizeof(*out));
        out->name[0] = '/';
        out->name[1] = '\0';
        out->attributes = FS_ATTR_DIRECTORY;
        out->is_dir = true;
        out->first_cluster = (g_type == 32) ? g_root_cluster : 0;
        return true;
    }

    uint32_t cluster = (g_type == 32) ? g_root_cluster : 0;
    bool fixed = (g_type != 32);
    struct dir_match match;

    for (;;) {
        size_t length = component_length(path);
        if (length == 0
         || !find_in_dir(cluster, fixed, path, length, &match)) {
            return false;
        }

        path = skip_separators(path + length);
        if (*path == '\0') {
            *out = match.entry;
            return true;
        }
        if (!match.entry.is_dir || match.entry.first_cluster < 2) {
            return false;
        }
        cluster = match.entry.first_cluster;
        fixed = false;
    }
}

static bool resolve_dir(const char *path, uint32_t *cluster, bool *fixed) {
    if (!g_mounted || path == NULL) {
        return false;
    }

    const char *cursor = skip_separators(path);
    if (*cursor == '\0') {
        *fixed = (g_type != 32);
        *cluster = (g_type == 32) ? g_root_cluster : 0;
        return true;
    }

    struct fs_entry entry;
    if (!resolve(path, &entry) || !entry.is_dir || entry.first_cluster < 2) {
        return false;
    }
    *cluster = entry.first_cluster;
    *fixed = false;
    return true;
}

static bool path_is_root(const char *path) {
    if (path == NULL) {
        return false;
    }
    const char *cursor = skip_separators(path);
    return *cursor == '\0';
}

/* ---- FAT and cluster writes ---------------------------------------------- */

static bool fat_write_raw_byte(uint32_t offset, uint8_t value) {
    if (g_device == NULL || g_device->write == NULL) {
        return false;
    }
    if (offset >= g_fat_size * FAT_SECTOR_SIZE) {
        return false;
    }
    for (uint32_t copy = 0; copy < g_fat_count; copy++) {
        uint64_t lba = (uint64_t)g_fat_start
                     + (uint64_t)copy * g_fat_size
                     + offset / FAT_SECTOR_SIZE;
        if (lba >= g_total_sectors) {
            return false;
        }
        uint8_t sector[FAT_SECTOR_SIZE];
        if (!block_read(g_device, lba, 1, sector)) {
            return false;
        }
        sector[offset % FAT_SECTOR_SIZE] = value;
        if (!block_write(g_device, lba, 1, sector)) {
            return false;
        }
    }
    g_fat_cache_valid = false;
    return true;
}

static bool fat_write_entry16(uint32_t offset, uint16_t value) {
    if (g_device == NULL || g_device->write == NULL) {
        return false;
    }
    if (offset + 2u > g_fat_size * FAT_SECTOR_SIZE) {
        return false;
    }
    for (uint32_t copy = 0; copy < g_fat_count; copy++) {
        uint64_t lba = (uint64_t)g_fat_start
                     + (uint64_t)copy * g_fat_size
                     + offset / FAT_SECTOR_SIZE;
        if (lba >= g_total_sectors) {
            return false;
        }
        uint8_t sector[FAT_SECTOR_SIZE];
        if (!block_read(g_device, lba, 1, sector)) {
            return false;
        }
        wr16(sector + (offset % FAT_SECTOR_SIZE), value);
        if (!block_write(g_device, lba, 1, sector)) {
            return false;
        }
    }
    g_fat_cache_valid = false;
    return true;
}

static bool fat_write_entry32(uint32_t offset, uint32_t value) {
    if (g_device == NULL || g_device->write == NULL) {
        return false;
    }
    if (offset + 4u > g_fat_size * FAT_SECTOR_SIZE) {
        return false;
    }
    for (uint32_t copy = 0; copy < g_fat_count; copy++) {
        uint64_t lba = (uint64_t)g_fat_start
                     + (uint64_t)copy * g_fat_size
                     + offset / FAT_SECTOR_SIZE;
        if (lba >= g_total_sectors) {
            return false;
        }
        uint8_t sector[FAT_SECTOR_SIZE];
        if (!block_read(g_device, lba, 1, sector)) {
            return false;
        }
        uint32_t within = offset % FAT_SECTOR_SIZE;
        uint32_t preserved = rd32(sector + within) & 0xF0000000u;
        wr32(sector + within, preserved | (value & 0x0FFFFFFFu));
        if (!block_write(g_device, lba, 1, sector)) {
            return false;
        }
    }
    g_fat_cache_valid = false;
    return true;
}

static bool fat_write_entry(uint32_t cluster, uint32_t value) {
    if (!g_mounted || cluster < 2 || cluster >= g_cluster_count + 2u) {
        return false;
    }
    if (g_type == 16) {
        return fat_write_entry16(cluster * 2u, (uint16_t)value);
    }
    if (g_type == 32) {
        return fat_write_entry32(cluster * 4u, value);
    }

    uint32_t offset = cluster + cluster / 2u;
    uint32_t fat_bytes = g_fat_size * FAT_SECTOR_SIZE;
    if (offset + 2u > fat_bytes) {
        return false;
    }
    uint8_t first = 0;
    uint8_t second = 0;
    if (!fat_read_byte(offset, &first) || !fat_read_byte(offset + 1u, &second)) {
        return false;
    }
    value &= 0x0FFFu;
    if ((cluster & 1u) != 0) {
        first = (uint8_t)((first & 0x0Fu) | ((value & 0x0Fu) << 4));
        second = (uint8_t)((value >> 4) & 0xFFu);
    } else {
        first = (uint8_t)(value & 0xFFu);
        second = (uint8_t)((second & 0xF0u) | ((value >> 8) & 0x0Fu));
    }
    if (!fat_write_raw_byte(offset, first)) {
        return false;
    }
    return fat_write_raw_byte(offset + 1u, second);
}

static uint32_t fat_eoc_value(void) {
    if (g_type == 12) {
        return 0x0FFFu;
    }
    if (g_type == 16) {
        return 0xFFFFu;
    }
    return 0x0FFFFFFFu;
}

static bool fat_alloc_cluster(uint32_t *result) {
    uint32_t start = g_alloc_hint;
    if (start < 2 || start >= g_cluster_count + 2u) {
        start = 2;
    }
    for (uint32_t pass = 0; pass < 2u; pass++) {
        uint32_t begin = (pass == 0) ? start : 2u;
        uint32_t end = (pass == 0) ? g_cluster_count + 2u : start;
        for (uint32_t cluster = begin; cluster < end; cluster++) {
            uint32_t value = 0;
            if (!fat_read_entry(cluster, &value)) {
                return false;
            }
            if (value == 0) {
                if (!fat_write_entry(cluster, fat_eoc_value())) {
                    return false;
                }
                uint32_t next = cluster + 1u;
                if (next >= g_cluster_count + 2u) {
                    next = 2;
                }
                g_alloc_hint = next;
                *result = cluster;
                return true;
            }
        }
    }
    return false;
}

static bool fat_free_chain(uint32_t first) {
    uint32_t cluster = first;
    uint32_t visited = 0;
    while (cluster >= 2 && cluster < g_cluster_count + 2u) {
        uint32_t next = 0;
        if (!fat_next(cluster, &next)) {
            return false;
        }
        if (!fat_write_entry(cluster, 0)) {
            return false;
        }
        visited++;
        if (visited > g_cluster_count) {
            return false;
        }
        if (next == 0) {
            break;
        }
        cluster = next;
    }
    return true;
}

static bool fat_alloc_chain(uint32_t cluster_count, uint32_t *first_out) {
    if (cluster_count == 0) {
        *first_out = 0;
        return true;
    }
    uint32_t first = 0;
    uint32_t previous = 0;
    for (uint32_t i = 0; i < cluster_count; i++) {
        uint32_t cluster = 0;
        if (!fat_alloc_cluster(&cluster)) {
            if (first >= 2) {
                (void)fat_free_chain(first);
            }
            return false;
        }
        if (i == 0) {
            first = cluster;
        } else if (!fat_write_entry(previous, cluster)) {
            (void)fat_free_chain(first);
            return false;
        }
        previous = cluster;
    }
    *first_out = first;
    return true;
}

static bool cluster_zero(uint32_t cluster) {
    uint8_t zero[FAT_SECTOR_SIZE];
    memset(zero, 0, sizeof(zero));
    uint32_t lba = cluster_lba(cluster);
    for (uint32_t sector = 0; sector < g_sectors_per_cluster; sector++) {
        if (!block_write(g_device, lba + sector, 1, zero)) {
            return false;
        }
    }
    return true;
}

static bool write_file_clusters(uint32_t first_cluster, const uint8_t *data,
                                uint32_t size) {
    uint32_t cluster = first_cluster;
    uint64_t processed = 0;
    uint32_t visited = 0;
    while (processed < (uint64_t)size) {
        if (cluster < 2 || cluster >= g_cluster_count + 2u) {
            return false;
        }
        uint32_t base_lba = cluster_lba(cluster);
        for (uint32_t sector_index = 0;
             sector_index < g_sectors_per_cluster; sector_index++) {
            uint8_t sector[FAT_SECTOR_SIZE];
            memset(sector, 0, sizeof(sector));
            uint64_t offset = processed + (uint64_t)sector_index * FAT_SECTOR_SIZE;
            if (offset < (uint64_t)size) {
                uint64_t remaining = (uint64_t)size - offset;
                uint32_t chunk = (remaining < FAT_SECTOR_SIZE)
                                     ? (uint32_t)remaining : FAT_SECTOR_SIZE;
                memcpy(sector, data + (size_t)offset, chunk);
            }
            if (!block_write(g_device, base_lba + sector_index, 1, sector)) {
                return false;
            }
        }
        processed += g_cluster_size;
        visited++;
        if (visited > g_cluster_count) {
            return false;
        }
        if (processed < (uint64_t)size) {
            uint32_t next = 0;
            if (!fat_next(cluster, &next) || next == 0) {
                return false;
            }
            cluster = next;
        }
    }
    return true;
}

/* ---- Directory entry writes ---------------------------------------------- */

static uint32_t dir_entries_per_cluster(void) {
    return (uint32_t)g_sectors_per_cluster * (FAT_SECTOR_SIZE / 32u);
}

static bool dir_capacity(uint32_t cluster, bool fixed, uint32_t *capacity) {
    if (fixed) {
        *capacity = g_root_entries;
        return true;
    }
    if (cluster < 2) {
        return false;
    }
    uint32_t count = 0;
    uint32_t current = cluster;
    for (;;) {
        if (current < 2 || current >= g_cluster_count + 2u) {
            return false;
        }
        count++;
        uint32_t next = 0;
        if (!fat_next(current, &next)) {
            return false;
        }
        if (next == 0) {
            break;
        }
        current = next;
        if (count > g_cluster_count) {
            return false;
        }
    }
    *capacity = count * dir_entries_per_cluster();
    return true;
}

static bool dir_slot_lba(uint32_t cluster, bool fixed, uint32_t index,
                         uint32_t *lba, uint32_t *offset) {
    if (fixed) {
        if (index >= g_root_entries) {
            return false;
        }
        *lba = g_root_start + index / 16u;
        *offset = (index % 16u) * 32u;
        return true;
    }

    uint32_t per_cluster = dir_entries_per_cluster();
    uint32_t cluster_index = index / per_cluster;
    uint32_t within = index % per_cluster;
    uint32_t current = cluster;
    for (uint32_t i = 0; i < cluster_index; i++) {
        if (current < 2) {
            return false;
        }
        uint32_t next = 0;
        if (!fat_next(current, &next) || next == 0) {
            return false;
        }
        current = next;
    }
    if (current < 2 || current >= g_cluster_count + 2u) {
        return false;
    }
    *lba = cluster_lba(current) + within / 16u;
    *offset = (within % 16u) * 32u;
    return true;
}

static bool dir_read_slot(uint32_t cluster, bool fixed, uint32_t index,
                          uint8_t raw[32]) {
    uint32_t lba = 0;
    uint32_t offset = 0;
    if (!dir_slot_lba(cluster, fixed, index, &lba, &offset)) {
        return false;
    }
    if (!dir_read_sector(lba)) {
        return false;
    }
    memcpy(raw, &g_dir_cache[offset], 32);
    return true;
}

static bool dir_write_slot(uint32_t cluster, bool fixed, uint32_t index,
                           const uint8_t raw[32]) {
    uint32_t lba = 0;
    uint32_t offset = 0;
    if (!dir_slot_lba(cluster, fixed, index, &lba, &offset)) {
        return false;
    }
    if (!dir_read_sector(lba)) {
        return false;
    }
    memcpy(&g_dir_cache[offset], raw, 32);
    if (!block_write(g_device, lba, 1, g_dir_cache)) {
        g_dir_cache_valid = false;
        return false;
    }
    return true;
}

static bool dir_append_cluster(uint32_t dir_cluster) {
    if (dir_cluster < 2) {
        return false;
    }
    uint32_t new_cluster = 0;
    if (!fat_alloc_cluster(&new_cluster)) {
        return false;
    }
    if (!cluster_zero(new_cluster)) {
        (void)fat_write_entry(new_cluster, 0);
        return false;
    }
    uint32_t last = dir_cluster;
    uint32_t guard = 0;
    for (;;) {
        uint32_t next = 0;
        if (!fat_next(last, &next)) {
            (void)fat_write_entry(new_cluster, 0);
            return false;
        }
        if (next == 0) {
            break;
        }
        last = next;
        if (++guard > g_cluster_count) {
            (void)fat_write_entry(new_cluster, 0);
            return false;
        }
    }
    if (!fat_write_entry(last, new_cluster)) {
        (void)fat_write_entry(new_cluster, 0);
        return false;
    }
    return true;
}

static bool dir_find_free_run(uint32_t dir_cluster, bool fixed,
                              uint32_t needed, uint32_t *start_out,
                              bool *from_end_out) {
    if (needed == 0 || needed > dir_entries_per_cluster()) {
        return false;
    }
    uint32_t append_attempts = 0;
    for (;;) {
        uint32_t capacity = 0;
        if (!dir_capacity(dir_cluster, fixed, &capacity)) {
            return false;
        }
        bool need_append = false;
        uint32_t index = 0;
        uint8_t raw[32];
        while (index < capacity) {
            if (!dir_read_slot(dir_cluster, fixed, index, raw)) {
                return false;
            }
            if (raw[0] == 0x00) {
                if (capacity - index >= needed) {
                    *start_out = index;
                    *from_end_out = true;
                    return true;
                }
                need_append = true;
                break;
            }
            if (raw[0] == 0xE5) {
                uint32_t run_start = index;
                uint32_t run = 0;
                while (index < capacity && run < needed) {
                    if (run > 0
                     && !dir_read_slot(dir_cluster, fixed, index, raw)) {
                        return false;
                    }
                    if (raw[0] != 0xE5) {
                        break;
                    }
                    run++;
                    index++;
                }
                if (run >= needed) {
                    *start_out = run_start;
                    *from_end_out = false;
                    return true;
                }
                continue;
            }
            index++;
        }
        if (need_append || index >= capacity) {
            if (fixed || append_attempts >= 4u) {
                return false;
            }
            if (!dir_append_cluster(dir_cluster)) {
                return false;
            }
            append_attempts++;
        }
    }
}

static bool short_char_allowed(char character) {
    if ((character >= 'A' && character <= 'Z')
     || (character >= '0' && character <= '9')) {
        return true;
    }
    const char *allowed = "$%'-_@~`!(){}^#&";
    for (size_t i = 0; allowed[i] != '\0'; i++) {
        if (allowed[i] == character) {
            return true;
        }
    }
    return false;
}

struct short_plan {
    char direct[11];
    bool needs_lfn;
};

static bool plan_short_name(const char *name, size_t length,
                            struct short_plan *plan) {
    if (name == NULL || length == 0 || length > LFN_MAX_CHARS) {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        unsigned char character = (unsigned char)name[i];
        if (character < 0x20u || character > 0x7Eu) {
            return false;
        }
    }
    if ((length == 1 && name[0] == '.')
     || (length == 2 && name[0] == '.' && name[1] == '.')) {
        return false;
    }

    size_t dot = length;
    for (size_t i = length; i > 0; i--) {
        if (name[i - 1] == '.') {
            dot = i - 1u;
            break;
        }
    }
    size_t base_length = (dot < length) ? dot : length;
    size_t ext_length = (dot < length) ? (length - dot - 1u) : 0;
    if (base_length == 0 || base_length > LFN_MAX_CHARS
     || ext_length > LFN_MAX_CHARS) {
        return false;
    }

    char clean_base[LFN_MAX_CHARS + 1u];
    char clean_ext[LFN_MAX_CHARS + 1u];
    bool invalid = false;
    for (size_t i = 0; i < base_length; i++) {
        char character = name[i];
        if (character >= 'a' && character <= 'z') {
            character = (char)(character - 'a' + 'A');
        }
        if (!short_char_allowed(character)) {
            invalid = true;
            character = '_';
        }
        clean_base[i] = character;
    }
    clean_base[base_length] = '\0';
    for (size_t i = 0; i < ext_length; i++) {
        char character = name[dot + 1u + i];
        if (character >= 'a' && character <= 'z') {
            character = (char)(character - 'a' + 'A');
        }
        if (!short_char_allowed(character)) {
            invalid = true;
            character = '_';
        }
        clean_ext[i] = character;
    }
    clean_ext[ext_length] = '\0';

    memset(plan->direct, ' ', 11);
    bool simple = !invalid && base_length <= 8u && ext_length <= 3u;
    if (simple) {
        for (size_t i = 0; i < base_length; i++) {
            plan->direct[i] = clean_base[i];
        }
        for (size_t i = 0; i < ext_length; i++) {
            plan->direct[8u + i] = clean_ext[i];
        }
        plan->needs_lfn = false;
        return true;
    }

    size_t prefix_length = base_length > 6u ? 6u : base_length;
    for (size_t i = 0; i < prefix_length; i++) {
        plan->direct[i] = clean_base[i];
    }
    plan->direct[prefix_length] = '~';
    plan->direct[prefix_length + 1u] = '1';
    size_t ext_copy = ext_length > 3u ? 3u : ext_length;
    for (size_t i = 0; i < ext_copy; i++) {
        plan->direct[8u + i] = clean_ext[i];
    }
    plan->needs_lfn = true;
    return true;
}

static bool dir_alias_used(uint32_t cluster, bool fixed,
                           const char short11[11]) {
    struct dir_iter iter;
    dir_open(&iter, cluster, fixed);
    uint8_t raw[32];
    while (dir_next(&iter, raw)) {
        if (raw[0] == 0x00) {
            break;
        }
        if (raw[0] == 0xE5 || entry_is_lfn(raw)
         || (raw[11] & FS_ATTR_VOLUME_ID) != 0) {
            continue;
        }
        bool same = true;
        for (size_t i = 0; i < 11; i++) {
            uint8_t stored = raw[i];
            if (i == 0 && stored == 0x05u) {
                stored = 0xE5u;
            }
            if (stored != (uint8_t)short11[i]) {
                same = false;
                break;
            }
        }
        if (same) {
            return true;
        }
    }
    return false;
}

static bool next_alias(char alias[11]) {
    for (size_t i = 0; i < 8; i++) {
        if (alias[i] == '~' && i + 1u < 8u) {
            char digit = alias[i + 1u];
            if (digit >= '1' && digit < '9') {
                alias[i + 1u] = (char)(digit + 1);
                return true;
            }
        }
    }
    return false;
}

static bool dir_create_entry(uint32_t dir_cluster, bool fixed, const char *name,
                             size_t length, bool is_dir, uint32_t first_cluster,
                             uint32_t size) {
    struct short_plan plan;
    if (!plan_short_name(name, length, &plan)) {
        return false;
    }
    if (plan.needs_lfn) {
        bool found = false;
        for (uint32_t attempt = 0; attempt < 9u; attempt++) {
            if (!dir_alias_used(dir_cluster, fixed, plan.direct)) {
                found = true;
                break;
            }
            if (!next_alias(plan.direct)) {
                return false;
            }
        }
        if (!found) {
            return false;
        }
    }

    uint8_t total_lfn = 0;
    if (plan.needs_lfn) {
        total_lfn = (uint8_t)((length + 1u + 12u) / 13u);
    }
    uint32_t needed = (uint32_t)total_lfn + 1u;
    uint32_t start = 0;
    bool from_end = false;
    if (!dir_find_free_run(dir_cluster, fixed, needed, &start, &from_end)) {
        return false;
    }

    if (total_lfn > 0) {
        uint16_t units[LFN_MAX_CHUNKS * 13u];
        uint32_t unit_count = (uint32_t)total_lfn * 13u;
        for (uint32_t i = 0; i < unit_count; i++) {
            if (i < length) {
                units[i] = (uint16_t)(uint8_t)name[i];
            } else if (i == length) {
                units[i] = 0x0000u;
            } else {
                units[i] = 0xFFFFu;
            }
        }
        uint8_t checksum = lfn_checksum((const uint8_t *)plan.direct);
        for (uint8_t order = total_lfn; order >= 1u; order--) {
            uint8_t raw[32];
            memset(raw, 0, sizeof(raw));
            raw[0] = (uint8_t)(order | (order == total_lfn ? 0x40u : 0u));
            uint32_t base = (uint32_t)(order - 1u) * 13u;
            for (uint32_t i = 0; i < 5u; i++) {
                wr16(raw + 1u + i * 2u, units[base + i]);
            }
            raw[11] = 0x0Fu;
            raw[12] = 0u;
            raw[13] = checksum;
            for (uint32_t i = 0; i < 6u; i++) {
                wr16(raw + 14u + i * 2u, units[base + 5u + i]);
            }
            wr16(raw + 26u, 0u);
            wr16(raw + 28u, units[base + 11u]);
            wr16(raw + 30u, units[base + 12u]);
            uint32_t slot = start + (uint32_t)(total_lfn - order);
            if (!dir_write_slot(dir_cluster, fixed, slot, raw)) {
                return false;
            }
        }
    }

    uint8_t short_raw[32];
    memset(short_raw, 0, sizeof(short_raw));
    for (size_t i = 0; i < 11; i++) {
        short_raw[i] = (uint8_t)plan.direct[i];
    }
    short_raw[11] = is_dir ? FS_ATTR_DIRECTORY : FS_ATTR_ARCHIVE;
    wr16(short_raw + 20u, (uint16_t)((first_cluster >> 16) & 0xFFFFu));
    wr16(short_raw + 26u, (uint16_t)(first_cluster & 0xFFFFu));
    wr32(short_raw + 28u, is_dir ? 0u : size);
    if (!dir_write_slot(dir_cluster, fixed, start + total_lfn, short_raw)) {
        return false;
    }

    if (from_end) {
        uint32_t capacity = 0;
        if (dir_capacity(dir_cluster, fixed, &capacity)
         && start + needed < capacity) {
            uint8_t end_raw[32];
            memset(end_raw, 0, sizeof(end_raw));
            if (!dir_write_slot(dir_cluster, fixed, start + needed, end_raw)) {
                return false;
            }
        }
    }
    return true;
}

static bool dir_mark_deleted(uint32_t cluster, bool fixed, uint32_t start,
                             uint32_t end) {
    for (uint32_t index = start; index <= end; index++) {
        uint8_t raw[32];
        if (!dir_read_slot(cluster, fixed, index, raw)) {
            return false;
        }
        raw[0] = 0xE5u;
        if (!dir_write_slot(cluster, fixed, index, raw)) {
            return false;
        }
    }
    return true;
}

static bool remove_file_entry(uint32_t parent_cluster, bool fixed,
                              const struct dir_match *match) {
    if (!dir_mark_deleted(parent_cluster, fixed, match->start_index,
                          match->entry_index)) {
        return false;
    }
    if (match->entry.first_cluster >= 2) {
        if (!fat_free_chain(match->entry.first_cluster)) {
            return false;
        }
    }
    return true;
}

/* ---- Formatting and public filesystem API -------------------------------- */

struct format_geometry {
    uint8_t sectors_per_cluster;
    uint32_t fat_sectors;
    uint32_t clusters;
    uint32_t part_sectors;
};

static bool compute_format_geometry(uint32_t part_sectors, uint8_t spc,
                                    uint32_t *fat_out, uint32_t *clusters_out) {
    uint32_t fat = 1;
    for (uint32_t step = 0; step < 65536u; step++) {
        uint32_t metadata = FORMAT_RESERVED_SECTORS
                          + (uint32_t)FORMAT_FAT_COUNT * fat
                          + FORMAT_ROOT_SECTORS;
        if (part_sectors <= metadata) {
            return false;
        }
        uint32_t clusters = (part_sectors - metadata) / spc;
        if (clusters == 0) {
            return false;
        }
        uint64_t needed = ((uint64_t)(clusters + 2u) * 2u
                         + FAT_SECTOR_SIZE - 1u) / FAT_SECTOR_SIZE;
        if (needed == 0 || needed > 0xFFFFFFFFu) {
            return false;
        }
        if ((uint32_t)needed <= fat) {
            *fat_out = fat;
            *clusters_out = clusters;
            return true;
        }
        fat = (uint32_t)needed;
    }
    return false;
}

static bool choose_format_geometry(uint32_t available_sectors,
                                   struct format_geometry *geometry) {
    uint32_t part_sectors = available_sectors;
    uint8_t spc = 0;
    uint32_t fat = 0;
    uint32_t clusters = 0;

    static const uint8_t small_spc[3] = { 4, 2, 1 };
    for (size_t i = 0; i < 3; i++) {
        if (compute_format_geometry(part_sectors, small_spc[i], &fat, &clusters)
         && clusters >= FAT16_MIN_CLUSTERS
         && clusters <= FAT16_MAX_CLUSTERS) {
            spc = small_spc[i];
            break;
        }
    }
    if (spc == 0) {
        for (uint32_t candidate = 8; candidate <= 64u; candidate *= 2u) {
            if (compute_format_geometry(part_sectors, (uint8_t)candidate,
                                        &fat, &clusters)
             && clusters >= FAT16_MIN_CLUSTERS
             && clusters <= FAT16_MAX_CLUSTERS) {
                spc = (uint8_t)candidate;
                break;
            }
        }
    }
    if (spc == 0) {
        spc = 64;
        uint32_t max_fat = (uint32_t)(((uint64_t)(FAT16_MAX_CLUSTERS + 2u) * 2u
                                     + FAT_SECTOR_SIZE - 1u) / FAT_SECTOR_SIZE);
        uint64_t max_meta = (uint64_t)FORMAT_RESERVED_SECTORS
                          + (uint64_t)FORMAT_FAT_COUNT * max_fat
                          + FORMAT_ROOT_SECTORS;
        uint64_t max_part = (uint64_t)FAT16_MAX_CLUSTERS * spc + max_meta;
        if (max_part > 0xFFFFFFFFu) {
            max_part = 0xFFFFFFFFu;
        }
        if (part_sectors > (uint32_t)max_part) {
            part_sectors = (uint32_t)max_part;
        }
        if (!compute_format_geometry(part_sectors, spc, &fat, &clusters)
         || clusters < FAT16_MIN_CLUSTERS
         || clusters > FAT16_MAX_CLUSTERS) {
            return false;
        }
    }

    geometry->sectors_per_cluster = spc;
    geometry->fat_sectors = fat;
    geometry->clusters = clusters;
    geometry->part_sectors = part_sectors;
    return true;
}

static uint8_t g_zero_sectors[8u * FAT_SECTOR_SIZE];

static bool zero_sectors_at(struct block_device *device, uint64_t lba,
                            uint32_t count) {
    while (count > 0) {
        uint32_t batch = count > 8u ? 8u : count;
        if (!block_write(device, lba, batch, g_zero_sectors)) {
            return false;
        }
        lba += batch;
        count -= batch;
    }
    return true;
}

static void sanitize_volume_label(const char *label, char out[11]) {
    memset(out, ' ', 11);
    const char *source = (label != NULL && label[0] != '\0') ? label : "EASYOS";
    for (size_t i = 0; i < 11u && source[i] != '\0'; i++) {
        char character = source[i];
        if (character >= 'a' && character <= 'z') {
            character = (char)(character - 'a' + 'A');
        }
        if ((unsigned char)character < 0x20u
         || (unsigned char)character > 0x7Eu) {
            character = '_';
        }
        out[i] = character;
    }
}

/* Write one FAT16 volume (boot sector, both FAT copies, empty root
 * directory) starting at part_lba; label becomes the volume label. */
static bool write_fat_volume(struct block_device *device, uint64_t part_lba,
                             const struct format_geometry *geometry,
                             const char *label) {
    uint8_t boot[FAT_SECTOR_SIZE];
    memset(boot, 0, sizeof(boot));
    boot[0] = 0xEB;
    boot[1] = 0x3C;
    boot[2] = 0x90;
    memcpy(boot + 3, "EASYOS  ", 8);
    wr16(boot + 11, FAT_SECTOR_SIZE);
    boot[13] = geometry->sectors_per_cluster;
    wr16(boot + 14, FORMAT_RESERVED_SECTORS);
    boot[16] = FORMAT_FAT_COUNT;
    wr16(boot + 17, FORMAT_ROOT_ENTRIES);
    if (geometry->part_sectors < 65536u) {
        wr16(boot + 19, (uint16_t)geometry->part_sectors);
    } else {
        wr32(boot + 32, geometry->part_sectors);
    }
    boot[21] = 0xF8;
    wr16(boot + 22, (uint16_t)geometry->fat_sectors);
    wr16(boot + 24, 63);
    wr16(boot + 26, 255);
    wr32(boot + 28, (uint32_t)part_lba);
    boot[36] = 0x80;
    boot[37] = 0x00;
    boot[38] = 0x29;
    wr32(boot + 39, 0x45415359u);

    char volume_label[11];
    sanitize_volume_label(label, volume_label);
    memcpy(boot + 43, volume_label, 11);
    memcpy(boot + 54, "FAT16   ", 8);
    boot[510] = 0x55;
    boot[511] = 0xAA;

    if (!block_write(device, part_lba, 1, boot)) {
        return false;
    }

    uint64_t fat_lba = part_lba + FORMAT_RESERVED_SECTORS;
    uint32_t total_fat_sectors =
        (uint32_t)FORMAT_FAT_COUNT * geometry->fat_sectors;
    if (!zero_sectors_at(device, fat_lba, total_fat_sectors)) {
        return false;
    }
    for (uint32_t copy = 0; copy < FORMAT_FAT_COUNT; copy++) {
        uint8_t fat_sector[FAT_SECTOR_SIZE];
        memset(fat_sector, 0, sizeof(fat_sector));
        wr16(fat_sector, 0xFFF8);
        wr16(fat_sector + 2, 0xFFFF);
        uint64_t lba = fat_lba + (uint64_t)copy * geometry->fat_sectors;
        if (!block_write(device, lba, 1, fat_sector)) {
            return false;
        }
    }

    uint64_t root_lba = fat_lba + total_fat_sectors;
    if (!zero_sectors_at(device, root_lba, FORMAT_ROOT_SECTORS)) {
        return false;
    }
    return true;
}

/*
 * Two-partition layout for disks of at least FORMAT_SPLIT_MIN_SECTORS: a
 * small active boot partition at LBA 2048 (the kernel and the Limine
 * files) and a data partition covering the rest of the disk. The LBA range
 * before the first partition (including the Limine BIOS stage 2 at LBA 8)
 * stays unpartitioned. Leaves the data partition mounted.
 */
static bool fs_format_split(struct block_device *device, const char *label) {
    uint64_t data_lba = FORMAT_PARTITION_LBA + FORMAT_BOOT_PART_SECTORS;
    uint64_t data_available64 = device->sector_count - data_lba;
    uint32_t data_available = data_available64 > 0xFFFFFFFFu
                                  ? 0xFFFFFFFFu : (uint32_t)data_available64;

    struct format_geometry boot_geometry;
    struct format_geometry data_geometry;
    if (!choose_format_geometry(FORMAT_BOOT_PART_SECTORS, &boot_geometry)
     || !choose_format_geometry(data_available, &data_geometry)) {
        return false;
    }

    uint8_t sector[FAT_SECTOR_SIZE];
    memset(sector, 0, sizeof(sector));
    sector[446] = 0x80;                  /* the boot partition is active */
    sector[446 + 4] = 0x0E;
    wr32(sector + 446 + 8, FORMAT_PARTITION_LBA);
    wr32(sector + 446 + 12, FORMAT_BOOT_PART_SECTORS);
    uint8_t *data_entry = sector + 446 + 16u;
    data_entry[4] = 0x0E;
    wr32(data_entry + 8, (uint32_t)data_lba);
    wr32(data_entry + 12, data_geometry.part_sectors);
    sector[510] = 0x55;
    sector[511] = 0xAA;
    if (!block_write(device, 0, 1, sector)) {
        return false;
    }

    if (!write_fat_volume(device, FORMAT_PARTITION_LBA, &boot_geometry,
                          "EASYOS")
     || !write_fat_volume(device, data_lba, &data_geometry, label)) {
        return false;
    }
    if (!block_flush(device)) {
        return false;
    }
    return fs_mount(device);  /* the last FAT partition: the data volume */
}

bool fs_format(struct block_device *device, const char *label) {
    if (device == NULL || device->read == NULL || device->write == NULL
     || device->sector_size != FAT_SECTOR_SIZE
     || block_is_read_only(device)) {
        return false;
    }
    if (device->sector_count < FORMAT_MIN_DISK_SECTORS) {
        return false;
    }

    fs_unmount();

    if (device->sector_count >= FORMAT_SPLIT_MIN_SECTORS) {
        return fs_format_split(device, label);
    }

    /* Small disk: the legacy single-partition layout - one active FAT16
     * partition at LBA 2048 covering the rest of the disk. */
    uint64_t available64 = device->sector_count - FORMAT_PARTITION_LBA;
    uint32_t available = available64 > 0xFFFFFFFFu
                             ? 0xFFFFFFFFu : (uint32_t)available64;
    struct format_geometry geometry;
    if (!choose_format_geometry(available, &geometry)) {
        return false;
    }

    uint8_t sector[FAT_SECTOR_SIZE];
    memset(sector, 0, sizeof(sector));
    sector[446] = 0x80;
    sector[446 + 4] = 0x0E;
    wr32(sector + 446 + 8, FORMAT_PARTITION_LBA);
    wr32(sector + 446 + 12, geometry.part_sectors);
    sector[510] = 0x55;
    sector[511] = 0xAA;
    if (!block_write(device, 0, 1, sector)) {
        return false;
    }

    if (!write_fat_volume(device, FORMAT_PARTITION_LBA, &geometry, label)) {
        return false;
    }
    if (!block_flush(device)) {
        return false;
    }
    return fs_mount(device);
}

/*
 * Validate the FAT volume that starts at start_lba on parent and spans at
 * most sector_count sectors. On success the parsed geometry is returned;
 * the wrapper device is only used for reads, so the global mount state is
 * untouched.
 */
static bool probe_fat_volume(struct block_device *parent, uint64_t start_lba,
                             uint64_t sector_count,
                             struct volume_geometry *geometry) {
    struct partition_device probe;
    memset(&probe, 0, sizeof(probe));
    probe.parent = parent;
    probe.start_lba = start_lba;
    probe.device.sector_size = FAT_SECTOR_SIZE;
    probe.device.sector_count = sector_count;
    probe.device.read = partition_read;
    probe.device.context = &probe;

    uint8_t part_boot[FAT_SECTOR_SIZE];
    if (!block_read(&probe.device, 0, 1, part_boot)) {
        return false;
    }
    if (part_boot[510] != 0x55 || part_boot[511] != 0xAA) {
        return false;
    }
    return parse_bpb(part_boot, &probe.device, geometry);
}

/*
 * Mount device: a raw FAT volume at sector 0 when it has one, otherwise the
 * FAT partitions from the MBR table (types 0x01/0x04/0x06/0x0B/0x0C/0x0E).
 * With boot_first false (fs_mount) the last valid FAT partition wins - on a
 * disk formatted by fs_format() that is the data partition, so ordinary
 * file operations never touch the boot volume; with boot_first true
 * (fs_mount_boot) the first one wins - the boot partition.
 */
static bool mount_fat_partitions(struct block_device *device,
                                 bool boot_first) {
    fs_unmount();
    if (device == NULL || device->read == NULL
     || device->sector_size != FAT_SECTOR_SIZE) {
        return false;
    }

    uint8_t sector0[FAT_SECTOR_SIZE];
    if (!block_read(device, 0, 1, sector0)) {
        return false;
    }
    if (sector0[510] != 0x55 || sector0[511] != 0xAA) {
        return false;
    }

    struct volume_geometry geometry;
    if (parse_bpb(sector0, device, &geometry)) {
        g_device = device;
        apply_geometry(&geometry);
        g_mounted = true;
        return true;
    }

    bool found = false;
    uint64_t part_start = 0;
    uint32_t part_count = 0;
    uint32_t part_index = 0;
    for (uint32_t index = 0; index < 4u; index++) {
        const uint8_t *entry = sector0 + 446u + index * 16u;
        uint8_t type = entry[4];
        uint32_t start = rd32(entry + 8);
        uint32_t count = rd32(entry + 12);
        if (!is_fat_partition_type(type) || start == 0 || count == 0) {
            continue;
        }
        if ((uint64_t)start >= device->sector_count) {
            continue;
        }
        uint64_t remaining = device->sector_count - start;
        if ((uint64_t)count > remaining) {
            count = (uint32_t)remaining;
        }
        if (count == 0) {
            continue;
        }
        struct volume_geometry part_geometry;
        if (!probe_fat_volume(device, start, count, &part_geometry)) {
            continue;
        }
        part_start = start;
        part_count = count;
        part_index = index;
        geometry = part_geometry;
        found = true;
        if (boot_first) {
            break;
        }
    }
    if (!found) {
        return false;
    }

    setup_partition(device, part_start, part_count, part_index);
    g_device = &g_partition.device;
    apply_geometry(&geometry);
    g_mounted = true;
    return true;
}

bool fs_mount(struct block_device *device) {
    return mount_fat_partitions(device, false);
}

bool fs_mount_boot(struct block_device *device) {
    return mount_fat_partitions(device, true);
}

bool fs_init(void) {
    fs_unmount();
    if (!ata_init()) {
        return false;
    }
    for (int i = 0; i < ata_disk_count(); i++) {
        if (fs_mount(ata_disk(i))) {
            return true;
        }
    }
    return false;
}

void fs_unmount(void) {
    g_device = NULL;
    g_mounted = false;
    g_type = 0;
    g_sectors_per_cluster = 0;
    g_fat_start = 0;
    g_fat_size = 0;
    g_fat_count = 0;
    g_root_start = 0;
    g_root_entries = 0;
    g_root_cluster = 0;
    g_first_data = 0;
    g_cluster_count = 0;
    g_cluster_size = 0;
    g_total_sectors = 0;
    g_alloc_hint = 2;
    invalidate_caches();
}

bool fs_is_mounted(void) {
    return g_mounted;
}

struct block_device *fs_device(void) {
    return g_device;
}

const char *fs_type(void) {
    switch (g_type) {
        case 12: return "FAT12";
        case 16: return "FAT16";
        case 32: return "FAT32";
        default: return "none";
    }
}

uint32_t fs_sector_size(void) {
    return FAT_SECTOR_SIZE;
}

uint64_t fs_total_bytes(void) {
    return (uint64_t)g_total_sectors * FAT_SECTOR_SIZE;
}

uint64_t fs_free_bytes(void) {
    if (!g_mounted) {
        return 0;
    }
    uint64_t free_clusters = 0;
    for (uint32_t cluster = 2; cluster < g_cluster_count + 2u; cluster++) {
        uint32_t value = 0;
        if (!fat_read_entry(cluster, &value)) {
            return 0;
        }
        if (value == 0) {
            free_clusters++;
        }
    }
    return free_clusters * g_cluster_size;
}

bool fs_is_read_only(void) {
    return !g_mounted || g_device == NULL || g_device->write == NULL;
}

bool fs_stat(const char *path, struct fs_entry *entry) {
    if (entry == NULL) {
        return false;
    }
    return resolve(path, entry);
}

bool fs_exists(const char *path) {
    struct fs_entry entry;
    return resolve(path, &entry);
}

int fs_list(const char *path, struct fs_entry *entries, int max_entries) {
    if (!g_mounted || max_entries < 0) {
        return -1;
    }

    uint32_t cluster = 0;
    bool fixed = false;
    if (!resolve_dir(path, &cluster, &fixed)) {
        return -1;
    }

    struct dir_iter iter;
    dir_open(&iter, cluster, fixed);
    struct lfn_builder lfn;
    lfn_reset(&lfn);

    int total = 0;
    uint8_t raw[32];
    while (dir_next(&iter, raw)) {
        if (raw[0] == 0x00) {
            break;
        }
        if (raw[0] == 0xE5) {
            lfn_reset(&lfn);
            continue;
        }
        if (entry_is_lfn(raw)) {
            (void)lfn_feed(&lfn, raw, 0);
            continue;
        }
        char long_name[LFN_MAX_CHARS + 1u];
        bool has_long = lfn_finish(&lfn, raw, long_name, sizeof(long_name));
        bool usable = entry_is_usable(raw);
        bool dot = usable && entry_is_dot(raw);
        lfn_reset(&lfn);
        if (!usable || dot) {
            continue;
        }
        if (entries != NULL && total < max_entries) {
            fill_entry(raw, has_long ? long_name : NULL, &entries[total]);
        }
        total++;
    }
    return total;
}

bool fs_read_file(const char *path, void *buffer, size_t capacity,
                  size_t *out_size) {
    if (out_size != NULL) {
        *out_size = 0;
    }
    if (!g_mounted) {
        return false;
    }

    struct fs_entry entry;
    if (!resolve(path, &entry) || entry.is_dir) {
        return false;
    }

    size_t size = entry.size;
    if (out_size != NULL) {
        *out_size = size;
    }
    if (size == 0) {
        return true;
    }
    if (buffer == NULL || capacity == 0) {
        return false;
    }

    size_t to_read = (size < capacity) ? size : capacity;
    size_t done = 0;
    uint32_t cluster = entry.first_cluster;
    uint32_t offset_in_cluster = 0;

    while (done < to_read) {
        if (cluster < 2) {
            return false;
        }

        uint8_t sector[FAT_SECTOR_SIZE];
        uint32_t lba = cluster_lba(cluster) + offset_in_cluster / FAT_SECTOR_SIZE;
        if (!block_read(g_device, lba, 1, sector)) {
            return false;
        }

        uint32_t within = offset_in_cluster % FAT_SECTOR_SIZE;
        size_t chunk = FAT_SECTOR_SIZE - within;
        if (chunk > to_read - done) {
            chunk = to_read - done;
        }
        memcpy((uint8_t *)buffer + done, sector + within, chunk);
        done += chunk;
        offset_in_cluster += (uint32_t)chunk;

        if (offset_in_cluster >= g_cluster_size) {
            offset_in_cluster = 0;
            uint32_t next = 0;
            if (!fat_next(cluster, &next)) {
                return false;
            }
            cluster = next;
        }
    }

    return size <= capacity;
}

long long fs_file_size(const char *path) {
    struct fs_entry entry;
    if (!resolve(path, &entry) || entry.is_dir) {
        return -1;
    }
    return (long long)entry.size;
}

static bool split_parent(const char *path, char *parent, size_t parent_capacity,
                         const char **leaf, size_t *leaf_length) {
    if (path == NULL || parent == NULL || leaf == NULL || leaf_length == NULL) {
        return false;
    }
    size_t length = strlen(path);
    if (length == 0 || length >= FS_MAX_PATH) {
        return false;
    }
    size_t start = 0;
    while (start < length && (path[start] == '/' || path[start] == '\\')) {
        start++;
    }
    size_t end = length;
    while (end > start && (path[end - 1u] == '/' || path[end - 1u] == '\\')) {
        end--;
    }
    if (start == end) {
        return false;
    }
    size_t leaf_start = end;
    while (leaf_start > start
        && path[leaf_start - 1u] != '/' && path[leaf_start - 1u] != '\\') {
        leaf_start--;
    }
    size_t name_length = end - leaf_start;
    if (name_length == 0 || name_length > LFN_MAX_CHARS) {
        return false;
    }
    if (leaf_start >= parent_capacity) {
        return false;
    }
    memcpy(parent, path, leaf_start);
    parent[leaf_start] = '\0';
    *leaf = path + leaf_start;
    *leaf_length = name_length;
    return true;
}

bool fs_mkdir(const char *path) {
    if (!g_mounted || g_device == NULL || g_device->write == NULL) {
        return false;
    }
    char parent[FS_MAX_PATH];
    const char *leaf = NULL;
    size_t leaf_length = 0;
    if (!split_parent(path, parent, sizeof(parent), &leaf, &leaf_length)) {
        return false;
    }
    uint32_t parent_cluster = 0;
    bool fixed = false;
    if (!resolve_dir(parent, &parent_cluster, &fixed)) {
        return false;
    }
    if (find_in_dir(parent_cluster, fixed, leaf, leaf_length, NULL)) {
        return false;
    }

    struct short_plan plan;
    if (!plan_short_name(leaf, leaf_length, &plan)) {
        return false;
    }

    uint32_t new_cluster = 0;
    if (!fat_alloc_cluster(&new_cluster)) {
        return false;
    }
    if (!cluster_zero(new_cluster)) {
        (void)fat_write_entry(new_cluster, 0);
        return false;
    }

    bool parent_is_root = path_is_root(parent);
    uint32_t parent_entry_cluster = parent_is_root ? 0u : parent_cluster;
    uint8_t dot_sector[FAT_SECTOR_SIZE];
    memset(dot_sector, 0, sizeof(dot_sector));
    memcpy(dot_sector, ".          ", 11);
    dot_sector[11] = FS_ATTR_DIRECTORY;
    wr16(dot_sector + 20u, (uint16_t)((new_cluster >> 16) & 0xFFFFu));
    wr16(dot_sector + 26u, (uint16_t)(new_cluster & 0xFFFFu));
    memcpy(dot_sector + 32u, "..         ", 11);
    dot_sector[32u + 11u] = FS_ATTR_DIRECTORY;
    wr16(dot_sector + 32u + 20u,
         (uint16_t)((parent_entry_cluster >> 16) & 0xFFFFu));
    wr16(dot_sector + 32u + 26u,
         (uint16_t)(parent_entry_cluster & 0xFFFFu));
    if (!block_write(g_device, cluster_lba(new_cluster), 1, dot_sector)) {
        (void)fat_write_entry(new_cluster, 0);
        return false;
    }

    if (!dir_create_entry(parent_cluster, fixed, leaf, leaf_length, true,
                          new_cluster, 0)) {
        (void)fat_free_chain(new_cluster);
        return false;
    }
    return block_flush(g_device);
}

bool fs_write_file(const char *path, const void *data, size_t size) {
    if (!g_mounted || g_device == NULL || g_device->write == NULL) {
        return false;
    }
    if (size > 0xFFFFFFFFu) {
        return false;
    }
    if (size > 0 && data == NULL) {
        return false;
    }

    char parent[FS_MAX_PATH];
    const char *leaf = NULL;
    size_t leaf_length = 0;
    if (!split_parent(path, parent, sizeof(parent), &leaf, &leaf_length)) {
        return false;
    }
    uint32_t parent_cluster = 0;
    bool fixed = false;
    if (!resolve_dir(parent, &parent_cluster, &fixed)) {
        return false;
    }

    struct dir_match existing;
    if (find_in_dir(parent_cluster, fixed, leaf, leaf_length, &existing)) {
        if (existing.entry.is_dir) {
            return false;
        }
        if (!remove_file_entry(parent_cluster, fixed, &existing)) {
            return false;
        }
    }

    uint32_t first_cluster = 0;
    if (size > 0) {
        uint64_t cluster_count = ((uint64_t)size + g_cluster_size - 1u)
                               / g_cluster_size;
        if (cluster_count > g_cluster_count) {
            return false;
        }
        if (!fat_alloc_chain((uint32_t)cluster_count, &first_cluster)) {
            return false;
        }
        if (!write_file_clusters(first_cluster, (const uint8_t *)data,
                                 (uint32_t)size)) {
            (void)fat_free_chain(first_cluster);
            return false;
        }
    }
    if (!dir_create_entry(parent_cluster, fixed, leaf, leaf_length, false,
                          first_cluster, (uint32_t)size)) {
        if (first_cluster >= 2) {
            (void)fat_free_chain(first_cluster);
        }
        return false;
    }
    return block_flush(g_device);
}
