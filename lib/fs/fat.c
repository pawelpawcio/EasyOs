/*
 * easyOs - read-only FAT12/FAT16/FAT32 filesystem driver.
 *
 * The driver understands the classic short 8.3 directory entries, walks
 * cluster chains and exposes paths relative to the volume root. Long file
 * names (VFAT LFN entries) are skipped, so a file shows up under its short
 * name. Only reads are implemented; there is no write support.
 *
 * Two one-sector caches (FAT and directory data) keep the number of block
 * reads low without needing a heap.
 */
#include <easyos/fs.h>
#include <easyos/ata.h>
#include <easyos/string.h>

#define FAT_SECTOR_SIZE 512u

static struct block_device *g_device;
static bool g_mounted;
static uint8_t g_type;              /* 12, 16 or 32 */
static uint8_t g_sectors_per_cluster;
static uint32_t g_fat_start;        /* first sector of the first FAT */
static uint32_t g_root_start;       /* first sector of the FAT12/16 root dir */
static uint32_t g_root_entries;
static uint32_t g_root_cluster;     /* FAT32 root directory cluster */
static uint32_t g_first_data;       /* first data sector */
static uint32_t g_cluster_count;
static uint32_t g_cluster_size;     /* bytes per cluster */
static uint32_t g_total_sectors;

static uint8_t g_fat_cache[FAT_SECTOR_SIZE];
static uint32_t g_fat_cache_lba;
static bool g_fat_cache_valid;
static uint8_t g_dir_cache[FAT_SECTOR_SIZE];
static uint32_t g_dir_cache_lba;
static bool g_dir_cache_valid;

static uint16_t rd16(const uint8_t *data) {
    return (uint16_t)((uint16_t)data[0] | ((uint16_t)data[1] << 8));
}

static uint32_t rd32(const uint8_t *data) {
    return (uint32_t)data[0]
         | ((uint32_t)data[1] << 8)
         | ((uint32_t)data[2] << 16)
         | ((uint32_t)data[3] << 24);
}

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
    if (cluster < 2 || cluster >= g_cluster_count + 2) {
        return false;
    }

    if (g_type == 12) {
        uint32_t offset = cluster + (cluster / 2u);
        uint8_t first = 0;
        uint8_t second = 0;
        if (!fat_read_byte(offset, &first) || !fat_read_byte(offset + 1, &second)) {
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
        if (!fat_read_byte(offset, &low) || !fat_read_byte(offset + 1, &high)) {
            return false;
        }
        *value = (uint32_t)low | ((uint32_t)high << 8);
        return true;
    }

    uint32_t offset = cluster * 4u;
    uint32_t raw = 0;
    for (uint32_t i = 0; i < 4; i++) {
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

/* ---- Directory iteration -------------------------------------------------- */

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

static void fill_entry(const uint8_t raw[32], struct fs_entry *entry) {
    memset(entry, 0, sizeof(*entry));
    format_name(raw, entry->name, sizeof(entry->name));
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

static bool find_in_dir(uint32_t cluster, bool fixed_root, const char *name,
                        size_t length, struct fs_entry *out) {
    char wanted[11];
    if (!parse_83(name, length, wanted)) {
        return false;
    }

    struct dir_iter iter;
    dir_open(&iter, cluster, fixed_root);

    uint8_t raw[32];
    while (dir_next(&iter, raw)) {
        if (raw[0] == 0x00) {
            break;
        }
        if (!entry_is_usable(raw)) {
            continue;
        }

        bool match = true;
        for (size_t i = 0; i < 11; i++) {
            uint8_t stored = raw[i];
            if (i == 0 && stored == 0x05u) {
                stored = 0xE5u;
            }
            if (stored != (uint8_t)wanted[i]) {
                match = false;
                break;
            }
        }
        if (match) {
            fill_entry(raw, out);
            return true;
        }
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

    for (;;) {
        size_t length = component_length(path);
        struct fs_entry found;
        if (!find_in_dir(cluster, fixed, path, length, &found)) {
            return false;
        }

        path = skip_separators(path + length);
        if (*path == '\0') {
            *out = found;
            return true;
        }
        if (!found.is_dir || found.first_cluster < 2) {
            return false;
        }
        cluster = found.first_cluster;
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

/* ---- Public API ----------------------------------------------------------- */

bool fs_mount(struct block_device *device) {
    fs_unmount();

    if (device == NULL || device->read == NULL
     || device->sector_size != FAT_SECTOR_SIZE) {
        return false;
    }

    uint8_t boot[FAT_SECTOR_SIZE];
    if (!block_read(device, 0, 1, boot)) {
        return false;
    }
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
    if (sectors_per_cluster == 0 || (sectors_per_cluster & (sectors_per_cluster - 1u)) != 0) {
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
    uint32_t clusters = (uint32_t)(((uint64_t)total - first_data) / sectors_per_cluster);
    if (clusters < 1) {
        return false;
    }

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

    g_device = device;
    g_type = type;
    g_sectors_per_cluster = sectors_per_cluster;
    g_fat_start = reserved_sectors;
    g_root_start = (uint32_t)((uint64_t)reserved_sectors
                            + (uint64_t)fat_count * fat_size);
    g_root_entries = root_entries;
    g_root_cluster = root_cluster;
    g_first_data = (uint32_t)first_data;
    g_cluster_count = clusters;
    g_cluster_size = (uint32_t)sectors_per_cluster * FAT_SECTOR_SIZE;
    g_total_sectors = total;
    g_fat_cache_valid = false;
    g_dir_cache_valid = false;
    g_mounted = true;
    return true;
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
    g_root_start = 0;
    g_root_entries = 0;
    g_root_cluster = 0;
    g_first_data = 0;
    g_cluster_count = 0;
    g_cluster_size = 0;
    g_total_sectors = 0;
    g_fat_cache_valid = false;
    g_dir_cache_valid = false;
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
    return true;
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

    int total = 0;
    uint8_t raw[32];
    while (dir_next(&iter, raw)) {
        if (raw[0] == 0x00) {
            break;
        }
        if (!entry_is_usable(raw) || entry_is_dot(raw)) {
            continue;
        }
        if (entries != NULL && total < max_entries) {
            fill_entry(raw, &entries[total]);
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
