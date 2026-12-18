/*
 * mkdisk - create a FAT16 disk image for the EasyOs filesystem example.
 *
 * This is a host tool (it runs on Windows, not in the kernel). It builds a
 * small FAT16 volume with 512-byte sectors and 2 KiB clusters and fills it
 * either with a built-in demo layout or with the contents of a folder.
 *
 * Usage:
 *   mkdisk <image> [source-dir] [size-mb]
 *
 *   image       output raw disk image (overwritten)
 *   source-dir  optional folder to pack; file names are converted to
 *               uppercase 8.3, subfolders become directories
 *   size-mb     optional image size, 9..127 MiB (default 16)
 *
 * Example:
 *   mkdisk build\disk.img
 *   mkdisk build\disk.img C:\Users\me\Documents\easyos-files 32
 *
 * This host tool still writes uppercase 8.3 short names so the layout stays
 * simple: long names are truncated and made unique with a "~N" suffix. The
 * in-kernel FAT driver reads both 8.3 names and VFAT long file names and can
 * create long names itself.
 */
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <easyos/fs.h>

#define SECTOR_SIZE 512u
#define SECTORS_PER_CLUSTER 4u
#define CLUSTER_SIZE (SECTOR_SIZE * SECTORS_PER_CLUSTER)
#define RESERVED_SECTORS 1u
#define FAT_COUNT 2u
#define ROOT_ENTRIES 512u
#define ROOT_DIR_SECTORS ((ROOT_ENTRIES * 32u) / SECTOR_SIZE)
#define MAX_FILE_SIZE (16u * 1024u * 1024u)

struct file_node {
    uint8_t name83[11];
    bool is_dir;
    uint8_t *data;
    uint32_t size;
    uint32_t first_cluster;
    struct file_node *children;
    struct file_node *next;
};

struct image {
    uint8_t *bytes;
    uint32_t total_sectors;
    uint32_t fat_sectors;
    uint32_t root_start;
    uint32_t first_data_sector;
    uint32_t clusters;
    uint16_t *fat;
    uint32_t next_cluster;
    bool failed;
};

static bool g_failed;

/* ---- Little-endian helpers ------------------------------------------------ */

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

/* ---- File tree ------------------------------------------------------------ */

static struct file_node *node_new(const uint8_t name[11], bool is_dir) {
    struct file_node *node = (struct file_node *)calloc(1, sizeof(*node));
    if (node == NULL) {
        g_failed = true;
        return NULL;
    }
    memcpy(node->name83, name, 11);
    node->is_dir = is_dir;
    return node;
}

static void node_add(struct file_node **list, struct file_node *node) {
    if (*list == NULL) {
        *list = node;
        return;
    }
    struct file_node *cursor = *list;
    while (cursor->next != NULL) {
        cursor = cursor->next;
    }
    cursor->next = node;
}

static void free_list(struct file_node *list) {
    while (list != NULL) {
        struct file_node *next = list->next;
        free(list->data);
        free_list(list->children);
        free(list);
        list = next;
    }
}

/* Convert a host file name to an uppercase 8.3 name. */
static bool make_83(const char *text, uint8_t out[11]) {
    memset(out, ' ', 11);

    size_t total = strlen(text);
    const char *dot = strrchr(text, '.');
    size_t base_length = total;
    const char *extension = NULL;
    size_t extension_length = 0;

    if (dot != NULL && dot != text) {
        base_length = (size_t)(dot - text);
        extension = dot + 1;
        extension_length = strlen(extension);
    }
    if (base_length == 0) {
        return false;
    }

    size_t base = 0;
    for (size_t i = 0; i < base_length && base < 8; i++) {
        char character = text[i];
        if (character >= 'a' && character <= 'z') {
            character = (char)(character - 'a' + 'A');
        }
        if (character < 0x21 || character > 0x7E || character == '.' || character == ' ') {
            character = '_';
        }
        out[base++] = (uint8_t)character;
    }

    size_t extension_out = 0;
    for (size_t i = 0; i < extension_length && extension_out < 3; i++) {
        char character = extension[i];
        if (character >= 'a' && character <= 'z') {
            character = (char)(character - 'a' + 'A');
        }
        if (character < 0x21 || character > 0x7E || character == '.' || character == ' ') {
            character = '_';
        }
        out[8 + extension_out++] = (uint8_t)character;
    }

    return base > 0;
}

static bool name_taken(const struct file_node *list, const uint8_t name[11]) {
    for (const struct file_node *node = list; node != NULL; node = node->next) {
        if (memcmp(node->name83, name, 11) == 0) {
            return true;
        }
    }
    return false;
}

/* Make a name unique inside a directory: NAME~1.EXT, NAME~2.EXT, ... */
static void unique_name(const struct file_node *siblings, uint8_t name[11]) {
    uint8_t original[11];
    memcpy(original, name, 11);

    unsigned suffix = 1;
    while (name_taken(siblings, name)) {
        char suffix_text[8];
        snprintf(suffix_text, sizeof(suffix_text), "~%u", suffix);
        size_t suffix_length = strlen(suffix_text);

        size_t base_length = 0;
        while (base_length < 8 && original[base_length] != ' ') {
            base_length++;
        }
        if (base_length + suffix_length > 8) {
            base_length = 8 - suffix_length;
        }

        memset(name, ' ', 11);
        memcpy(name, original, base_length);
        memcpy(name + base_length, suffix_text, suffix_length);
        memcpy(name + 8, original + 8, 3);

        suffix++;
        if (suffix > 9999) {
            break;
        }
    }
}

static struct file_node *add_node(struct file_node **list, const char *name,
                                  bool is_dir) {
    uint8_t name83[11];
    if (!make_83(name, name83)) {
        g_failed = true;
        return NULL;
    }
    unique_name(*list, name83);
    struct file_node *node = node_new(name83, is_dir);
    if (node != NULL) {
        node_add(list, node);
    }
    return node;
}

static struct file_node *add_dir(struct file_node **list, const char *name) {
    return add_node(list, name, true);
}

static void add_text(struct file_node **list, const char *name, const char *text) {
    struct file_node *node = add_node(list, name, false);
    if (node == NULL) {
        return;
    }
    node->size = (uint32_t)strlen(text);
    node->data = (uint8_t *)malloc(node->size > 0 ? node->size : 1);
    if (node->data == NULL) {
        g_failed = true;
        return;
    }
    if (node->size > 0) {
        memcpy(node->data, text, node->size);
    }
}

static struct file_node *default_tree(void) {
    struct file_node *root = NULL;

    add_text(&root, "HELLO.TXT",
             "Hello from the EasyOs FAT16 disk!\n"
             "\n"
             "This file lives on the FAT16 demo disk (IDE primary master).\n"
             "The kernel reads it with fs_read_file(\"HELLO.TXT\", ...).\n");

    add_text(&root, "README.TXT",
             "EasyOs disk image\n"
             "\n"
             "Generated by tools/mkdisk.c and rebuilt by build.bat.\n"
             "Pack your own folder with:\n"
             "  build\\mkdisk.exe build\\disk.img C:\\path\\to\\folder\n");

    struct file_node *docs = add_dir(&root, "DOCS");
    if (docs != NULL) {
        add_text(&docs->children, "INFO.TXT",
                 "The DOCS folder demonstrates path lookup:\n"
                 "  fs_list(\"DOCS\", ...)\n"
                 "  fs_read_file(\"DOCS/INFO.TXT\", ...)\n");
        add_text(&docs->children, "LICENSE.TXT",
                 "EasyOs is distributed under the GNU General Public License v2.\n"
                 "See the LICENSE file in the source repository.\n");

        struct file_node *sub = add_dir(&docs->children, "SUB");
        if (sub != NULL) {
            add_text(&sub->children, "DEEP.TXT",
                     "Nested folders work too: DOCS/SUB/DEEP.TXT\n");
        }
    }

    add_dir(&root, "EMPTY");

    return root;
}

/* ---- Host folder loading -------------------------------------------------- */

static bool read_file_data(const char *path, uint8_t **data, uint32_t *size) {
    *data = NULL;
    *size = 0;

    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return false;
    }

    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return false;
    }
    long length = ftell(file);
    if (length < 0 || (uint64_t)length > MAX_FILE_SIZE) {
        fclose(file);
        return false;
    }
    if (fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return false;
    }

    uint8_t *buffer = (uint8_t *)malloc(length > 0 ? (size_t)length : 1);
    if (buffer == NULL) {
        fclose(file);
        return false;
    }
    if (length > 0 && fread(buffer, 1, (size_t)length, file) != (size_t)length) {
        free(buffer);
        fclose(file);
        return false;
    }

    fclose(file);
    *data = buffer;
    *size = (uint32_t)length;
    return true;
}

static struct file_node *load_dir(const char *path, int depth, bool *ok) {
    if (depth > 8) {
        *ok = false;
        return NULL;
    }

    char pattern[1024];
    snprintf(pattern, sizeof(pattern), "%s\\*", path);

    WIN32_FIND_DATAA find;
    HANDLE handle = FindFirstFileA(pattern, &find);
    if (handle == INVALID_HANDLE_VALUE) {
        *ok = false;
        return NULL;
    }

    struct file_node *list = NULL;
    do {
        const char *name = find.cFileName;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
            continue;
        }
        if ((find.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0) {
            continue;
        }

        uint8_t name83[11];
        if (!make_83(name, name83)) {
            continue;
        }
        unique_name(list, name83);

        bool is_dir = (find.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        struct file_node *node = node_new(name83, is_dir);
        if (node == NULL) {
            *ok = false;
            break;
        }

        char full[1024];
        snprintf(full, sizeof(full), "%s\\%s", path, name);

        if (is_dir) {
            node->children = load_dir(full, depth + 1, ok);
            if (!*ok) {
                free(node);
                break;
            }
        } else if (!read_file_data(full, &node->data, &node->size)) {
            fprintf(stderr, "mkdisk: cannot read %s\n", full);
            free(node);
            *ok = false;
            break;
        }

        node_add(&list, node);
    } while (FindNextFileA(handle, &find));

    FindClose(handle);

    if (!*ok) {
        free_list(list);
        return NULL;
    }
    return list;
}

/* ---- FAT16 image ---------------------------------------------------------- */

static bool image_plan(struct image *image, unsigned size_mb) {
    memset(image, 0, sizeof(*image));
    image->total_sectors = size_mb * 2048u; /* 512-byte sectors per MiB */

    uint32_t fat_sectors = 1;
    uint32_t clusters = 0;
    for (int attempt = 0; attempt < 32; attempt++) {
        uint32_t data_sectors = image->total_sectors - RESERVED_SECTORS
                              - FAT_COUNT * fat_sectors - ROOT_DIR_SECTORS;
        clusters = data_sectors / SECTORS_PER_CLUSTER;
        uint32_t needed = ((clusters + 2u) * 2u + SECTOR_SIZE - 1u) / SECTOR_SIZE;
        if (needed == fat_sectors) {
            break;
        }
        fat_sectors = needed;
    }

    if (clusters < 4085u || clusters >= 65525u) {
        return false;
    }

    image->fat_sectors = fat_sectors;
    image->clusters = clusters;
    image->root_start = RESERVED_SECTORS + FAT_COUNT * fat_sectors;
    image->first_data_sector = image->root_start + ROOT_DIR_SECTORS;
    image->bytes = (uint8_t *)calloc((size_t)image->total_sectors * SECTOR_SIZE, 1);
    image->fat = (uint16_t *)calloc((size_t)clusters + 2u, sizeof(uint16_t));
    if (image->bytes == NULL || image->fat == NULL) {
        return false;
    }

    image->fat[0] = 0xFFF8u;
    image->fat[1] = 0xFFFFu;
    image->next_cluster = 2;
    return true;
}

static uint32_t alloc_cluster(struct image *image) {
    if (image->next_cluster >= image->clusters + 2u) {
        image->failed = true;
        return 0;
    }
    uint32_t cluster = image->next_cluster++;
    image->fat[cluster] = 0xFFFFu;
    return cluster;
}

static uint8_t *cluster_ptr(struct image *image, uint32_t cluster) {
    size_t sector = (size_t)image->first_data_sector
                  + (size_t)(cluster - 2u) * SECTORS_PER_CLUSTER;
    return image->bytes + sector * SECTOR_SIZE;
}

struct dir_writer {
    bool is_root;
    uint32_t first_cluster;
    uint32_t last_cluster;
    uint32_t cluster_count;
    uint32_t entries;
    uint32_t max_entries;
};

static void dir_add_raw(struct image *image, struct dir_writer *dir,
                        const uint8_t entry[32]) {
    if (dir->is_root) {
        if (dir->entries >= dir->max_entries) {
            image->failed = true;
            return;
        }
        uint8_t *root = image->bytes + (size_t)image->root_start * SECTOR_SIZE;
        memcpy(root + (size_t)dir->entries * 32u, entry, 32);
        dir->entries++;
        return;
    }

    uint32_t per_cluster = CLUSTER_SIZE / 32u;
    uint32_t index = dir->entries;

    if (index / per_cluster >= dir->cluster_count) {
        uint32_t cluster = alloc_cluster(image);
        if (cluster == 0) {
            return;
        }
        image->fat[dir->last_cluster] = (uint16_t)cluster;
        image->fat[cluster] = 0xFFFFu;
        dir->last_cluster = cluster;
        dir->cluster_count++;
    }

    uint32_t cluster = dir->first_cluster;
    for (uint32_t step = 0; step < index / per_cluster; step++) {
        uint32_t next = image->fat[cluster];
        if (next == 0 || next == 0xFFFFu) {
            image->failed = true;
            return;
        }
        cluster = next;
    }

    uint8_t *slot = cluster_ptr(image, cluster) + (index % per_cluster) * 32u;
    memcpy(slot, entry, 32);
    dir->entries++;
}

static void make_entry(uint8_t entry[32], const uint8_t name[11], uint8_t attributes,
                       uint32_t first_cluster, uint32_t size) {
    memset(entry, 0, 32);
    memcpy(entry, name, 11);
    entry[11] = attributes;

    /* 2026-01-01 00:00, so every entry has a valid DOS timestamp. */
    uint16_t date = (uint16_t)(((2026 - 1980) << 9) | (1 << 5) | 1);
    entry[16] = (uint8_t)(date & 0xFFu);
    entry[17] = (uint8_t)(date >> 8);
    entry[18] = entry[16];
    entry[19] = entry[17];
    entry[24] = entry[16];
    entry[25] = entry[17];

    entry[20] = (uint8_t)((first_cluster >> 16) & 0xFFu);
    entry[21] = (uint8_t)((first_cluster >> 24) & 0xFFu);
    entry[26] = (uint8_t)(first_cluster & 0xFFu);
    entry[27] = (uint8_t)((first_cluster >> 8) & 0xFFu);
    entry[28] = (uint8_t)(size & 0xFFu);
    entry[29] = (uint8_t)((size >> 8) & 0xFFu);
    entry[30] = (uint8_t)((size >> 16) & 0xFFu);
    entry[31] = (uint8_t)((size >> 24) & 0xFFu);
}

static void dir_add_entry(struct image *image, struct dir_writer *dir,
                          const uint8_t name[11], uint8_t attributes,
                          uint32_t first_cluster, uint32_t size) {
    uint8_t entry[32];
    make_entry(entry, name, attributes, first_cluster, size);
    dir_add_raw(image, dir, entry);
}

static void write_file(struct image *image, struct file_node *node) {
    if (node->size == 0) {
        node->first_cluster = 0;
        return;
    }

    uint32_t remaining = node->size;
    size_t offset = 0;
    uint32_t first = 0;
    uint32_t previous = 0;

    while (remaining > 0 && !image->failed) {
        uint32_t cluster = alloc_cluster(image);
        if (cluster == 0) {
            return;
        }
        if (previous == 0) {
            first = cluster;
        } else {
            image->fat[previous] = (uint16_t)cluster;
        }
        previous = cluster;

        uint32_t chunk = remaining < CLUSTER_SIZE ? remaining : CLUSTER_SIZE;
        memcpy(cluster_ptr(image, cluster), node->data + offset, chunk);
        offset += chunk;
        remaining -= chunk;
    }

    node->first_cluster = first;
}

static void write_tree(struct image *image, struct dir_writer *dir,
                       struct file_node *node) {
    while (node != NULL && !image->failed) {
        if (node->is_dir) {
            uint32_t cluster = alloc_cluster(image);
            if (cluster == 0) {
                return;
            }
            node->first_cluster = cluster;

            dir_add_entry(image, dir, node->name83, FS_ATTR_DIRECTORY, cluster, 0);

            struct dir_writer sub;
            memset(&sub, 0, sizeof(sub));
            sub.is_root = false;
            sub.first_cluster = cluster;
            sub.last_cluster = cluster;
            sub.cluster_count = 1;

            static const uint8_t dot[11] =
                { '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ' };
            static const uint8_t dotdot[11] =
                { '.', '.', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ', ' ' };
            uint32_t parent_cluster = dir->is_root ? 0 : dir->first_cluster;

            dir_add_entry(image, &sub, dot, FS_ATTR_DIRECTORY, cluster, 0);
            dir_add_entry(image, &sub, dotdot, FS_ATTR_DIRECTORY, parent_cluster, 0);
            write_tree(image, &sub, node->children);
        } else {
            write_file(image, node);
            dir_add_entry(image, dir, node->name83, FS_ATTR_ARCHIVE,
                          node->first_cluster, node->size);
        }
        node = node->next;
    }
}

static bool image_finish(struct image *image) {
    uint8_t *fat1 = image->bytes + (size_t)RESERVED_SECTORS * SECTOR_SIZE;
    size_t fat_bytes = (size_t)image->fat_sectors * SECTOR_SIZE;
    memset(fat1, 0, fat_bytes);

    for (uint32_t cluster = 0; cluster < image->clusters + 2u; cluster++) {
        wr16(fat1 + (size_t)cluster * 2u, image->fat[cluster]);
    }

    uint8_t *fat2 = image->bytes
                  + (size_t)(RESERVED_SECTORS + image->fat_sectors) * SECTOR_SIZE;
    memcpy(fat2, fat1, fat_bytes);

    uint8_t *boot = image->bytes;
    boot[0] = 0xEB;
    boot[1] = 0x3C;
    boot[2] = 0x90;
    memcpy(boot + 3, "EASYOS  ", 8);
    wr16(boot + 11, SECTOR_SIZE);
    boot[13] = SECTORS_PER_CLUSTER;
    wr16(boot + 14, RESERVED_SECTORS);
    boot[16] = FAT_COUNT;
    wr16(boot + 17, ROOT_ENTRIES);
    if (image->total_sectors < 65536u) {
        wr16(boot + 19, (uint16_t)image->total_sectors);
        wr32(boot + 32, 0);
    } else {
        wr16(boot + 19, 0);
        wr32(boot + 32, image->total_sectors);
    }
    boot[21] = 0xF8;
    wr16(boot + 22, (uint16_t)image->fat_sectors);
    wr16(boot + 24, 63);
    wr16(boot + 26, 255);
    wr32(boot + 28, 0);
    boot[36] = 0x80;
    boot[38] = 0x29;
    wr32(boot + 39, 0x1A2B3C4Du);
    memcpy(boot + 43, "EASYOS     ", 11);
    memcpy(boot + 54, "FAT16   ", 8);
    boot[510] = 0x55;
    boot[511] = 0xAA;

    return true;
}

static void count_tree(const struct file_node *node, unsigned *files,
                       unsigned *dirs) {
    for (; node != NULL; node = node->next) {
        if (node->is_dir) {
            (*dirs)++;
            count_tree(node->children, files, dirs);
        } else {
            (*files)++;
        }
    }
}

int main(int argc, char **argv) {
    if (argc < 2 || argc > 4) {
        fprintf(stderr,
                "Usage: mkdisk <image> [source-dir] [size-mb]\n"
                "  image       output raw disk image\n"
                "  source-dir  folder to pack (8.3 names), optional\n"
                "  size-mb     image size 9..127 MiB (default 16)\n");
        return 1;
    }

    const char *output = argv[1];
    const char *source = NULL;
    if (argc >= 3 && argv[2][0] != '\0' && strcmp(argv[2], "-") != 0) {
        source = argv[2];
    }

    unsigned size_mb = 16;
    if (argc >= 4) {
        char *end = NULL;
        unsigned long value = strtoul(argv[3], &end, 10);
        if (end == argv[3] || *end != '\0' || value < 9 || value > 127) {
            fprintf(stderr, "mkdisk: size-mb must be between 9 and 127\n");
            return 1;
        }
        size_mb = (unsigned)value;
    }

    bool ok = true;
    struct file_node *root = NULL;
    if (source != NULL) {
        root = load_dir(source, 0, &ok);
        if (!ok || root == NULL) {
            fprintf(stderr, "mkdisk: cannot read source directory '%s'\n", source);
            return 1;
        }
    } else {
        root = default_tree();
    }

    if (g_failed || root == NULL) {
        fprintf(stderr, "mkdisk: out of memory while building the file tree\n");
        free_list(root);
        return 1;
    }

    struct image image;
    if (!image_plan(&image, size_mb)) {
        fprintf(stderr, "mkdisk: cannot plan a FAT16 layout for %u MiB\n", size_mb);
        free_list(root);
        return 1;
    }

    struct dir_writer root_dir;
    memset(&root_dir, 0, sizeof(root_dir));
    root_dir.is_root = true;
    root_dir.max_entries = ROOT_ENTRIES;

    write_tree(&image, &root_dir, root);
    if (image.failed) {
        fprintf(stderr, "mkdisk: the source folder does not fit in a %u MiB image\n",
                size_mb);
        free(image.bytes);
        free(image.fat);
        free_list(root);
        return 1;
    }

    image_finish(&image);

    FILE *file = fopen(output, "wb");
    if (file == NULL) {
        fprintf(stderr, "mkdisk: cannot create '%s'\n", output);
        free(image.bytes);
        free(image.fat);
        free_list(root);
        return 1;
    }

    size_t image_bytes = (size_t)image.total_sectors * SECTOR_SIZE;
    bool written = fwrite(image.bytes, 1, image_bytes, file) == image_bytes;
    if (fclose(file) != 0) {
        written = false;
    }

    unsigned files = 0;
    unsigned dirs = 0;
    count_tree(root, &files, &dirs);

    free(image.bytes);
    free(image.fat);
    free_list(root);

    if (!written) {
        fprintf(stderr, "mkdisk: failed while writing '%s'\n", output);
        return 1;
    }

    printf("mkdisk: created %s (FAT16, %u MiB, %u files, %u folders)\n",
           output, size_mb, files, dirs);
    return 0;
}
