/*
 * easyOs - install the running system onto a formatted disk.
 *
 * easyos_install() writes the files carried as Limine modules (the running
 * kernel ELF, the Limine config and BIOS stage 3, the UEFI loader and the
 * host-generated BIOS boot blob) to the boot partition of a disk formatted
 * with fs_format(), then installs the Limine BIOS boot code in the MBR and
 * at LBA 8. The result boots in QEMU (BIOS or UEFI) directly from the disk.
 * easyos_install_files() copies the project's data files onto the data
 * partition, so file operations can never damage the boot volume.
 *
 * The boot blob layout is: [0..440) the MBR boot code, zero padding up to
 * file offset 0x1000, and from 0x1000 the Limine BIOS stage 2. tools/mkboot.c
 * generates it at build time with Limine's own bios-install tool.
 */
#include <easyos/install.h>
#include <easyos/easyos.h>
#include <easyos/fs.h>
#include <easyos/string.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BIOS_MBR_BYTES      440u
#define BIOS_STAGE_OFFSET   0x1000u
#define BIOS_STAGE_LBA      8u
#define BIOS_MAX_STAGE_SIZE 0x10000u

static const char *g_install_error = "";

static void set_error(const char *message) {
    g_install_error = message;
}

const char *easyos_install_error(void) {
    return g_install_error != NULL ? g_install_error : "";
}

static bool ends_with(const char *text, const char *suffix) {
    if (text == NULL || suffix == NULL) {
        return false;
    }
    size_t text_length = strlen(text);
    size_t suffix_length = strlen(suffix);
    if (suffix_length > text_length) {
        return false;
    }
    return strcmp(text + text_length - suffix_length, suffix) == 0;
}

static const struct limine_file *pick_module(
    const struct limine_module_response *response, const char *tag,
    const char *path_suffix) {
    if (response == NULL || response->modules == NULL) {
        return NULL;
    }
    for (uint64_t i = 0; i < response->module_count; i++) {
        const struct limine_file *file = response->modules[i];
        if (file == NULL || file->address == NULL || file->size == 0) {
            continue;
        }
        if (file->string != NULL && strcmp(file->string, tag) == 0) {
            return file;
        }
    }
    for (uint64_t i = 0; i < response->module_count; i++) {
        const struct limine_file *file = response->modules[i];
        if (file == NULL || file->address == NULL || file->size == 0) {
            continue;
        }
        if (ends_with(file->path, path_suffix)) {
            return file;
        }
    }
    return NULL;
}

static bool ensure_directory(const char *path) {
    struct fs_entry entry;
    if (fs_stat(path, &entry)) {
        return entry.is_dir;
    }
    return fs_mkdir(path);
}

static bool write_module_file(const char *path, const struct limine_file *file,
                              const char *error) {
    if (file->size > 0xFFFFFFFFu) {
        set_error(error);
        return false;
    }
    if (!fs_write_file(path, file->address, (size_t)file->size)) {
        set_error(error);
        return false;
    }
    return true;
}

static bool write_boot_code(struct block_device *device, const uint8_t *blob,
                            size_t blob_size) {
    if (blob_size <= BIOS_STAGE_OFFSET) {
        set_error("Limine BIOS boot blob is malformed");
        return false;
    }
    size_t stage_size = blob_size - BIOS_STAGE_OFFSET;
    if (stage_size > BIOS_MAX_STAGE_SIZE) {
        set_error("Limine BIOS stage 2 is too large for the boot area");
        return false;
    }

    uint8_t mbr[512];
    if (!block_read(device, 0, 1, mbr)) {
        set_error("could not read the disk MBR");
        return false;
    }
    if (mbr[510] != 0x55 || mbr[511] != 0xAA) {
        set_error("disk has no MBR partition table; format it with fs_format()");
        return false;
    }
    memcpy(mbr, blob, BIOS_MBR_BYTES);
    if (!block_write(device, 0, 1, mbr)) {
        set_error("failed to install the Limine MBR boot code");
        return false;
    }

    size_t sectors = (stage_size + 512u - 1u) / 512u;
    if (BIOS_STAGE_LBA + sectors > 2048u) {
        set_error("Limine BIOS stage 2 would overlap the FAT partition");
        return false;
    }
    for (size_t i = 0; i < sectors; i++) {
        uint8_t sector[512];
        memset(sector, 0, sizeof(sector));
        size_t offset = i * 512u;
        size_t remaining = stage_size - offset;
        size_t chunk = remaining < sizeof(sector) ? remaining : sizeof(sector);
        memcpy(sector, blob + BIOS_STAGE_OFFSET + offset, chunk);
        if (!block_write(device, BIOS_STAGE_LBA + i, 1, sector)) {
            set_error("failed to write the Limine BIOS stage 2");
            return false;
        }
    }
    return true;
}

bool easyos_install(struct block_device *device) {
    set_error("");

    if (device == NULL || device->read == NULL || device->write == NULL
     || device->sector_size != 512u || block_is_read_only(device)) {
        set_error("no writable 512-byte ATA disk to install on");
        return false;
    }

    const struct limine_module_response *response = module_request.response;
    if (response == NULL || response->modules == NULL
     || response->module_count == 0) {
        set_error("boot files were not loaded as Limine modules; "
                  "boot this kernel from a build ISO or installed disk");
        return false;
    }

    const struct limine_file *kernel =
        pick_module(response, "easyos-kernel", "/boot/easyos.elf");
    if (kernel == NULL) {
        set_error("missing Limine module: kernel ELF (easyos-kernel)");
        return false;
    }
    const struct limine_file *config =
        pick_module(response, "limine-conf", "/boot/limine/limine.conf");
    if (config == NULL) {
        set_error("missing Limine module: limine.conf (limine-conf)");
        return false;
    }
    const struct limine_file *bios_sys =
        pick_module(response, "limine-bios-sys", "/boot/limine/limine-bios.sys");
    if (bios_sys == NULL) {
        set_error("missing Limine module: limine-bios.sys (limine-bios-sys)");
        return false;
    }
    const struct limine_file *bios_boot =
        pick_module(response, "limine-bios-boot", "/boot/limine/limine-bios.bin");
    if (bios_boot == NULL) {
        set_error("missing Limine module: BIOS boot blob (limine-bios-boot)");
        return false;
    }
    const struct limine_file *uefi =
        pick_module(response, "uefi-loader", "/EFI/BOOT/BOOTX64.EFI");
    if (uefi == NULL) {
        set_error("missing Limine module: UEFI loader (uefi-loader)");
        return false;
    }

    if (!fs_mount_boot(device)) {
        set_error("disk has no boot partition; format it with fs_format() first");
        return false;
    }
    if (fs_device() == device) {
        fs_unmount();
        set_error("disk has no MBR partition table; format it with fs_format() first");
        return false;
    }
    if (fs_is_read_only()) {
        fs_unmount();
        set_error("the mounted filesystem is read-only");
        return false;
    }

    static const char *const directories[] = {
        "/boot", "/boot/limine", "/EFI", "/EFI/BOOT"
    };
    for (size_t i = 0; i < sizeof(directories) / sizeof(directories[0]); i++) {
        if (!ensure_directory(directories[i])) {
            set_error("could not create the boot directories on the disk");
            return false;
        }
    }

    if (!write_module_file("/boot/easyos.elf", kernel,
                           "failed to write /boot/easyos.elf")) {
        return false;
    }
    if (!write_module_file("/boot/limine/limine.conf", config,
                           "failed to write /boot/limine/limine.conf")) {
        return false;
    }
    if (!write_module_file("/boot/limine/limine-bios.sys", bios_sys,
                           "failed to write /boot/limine/limine-bios.sys")) {
        return false;
    }
    if (!write_module_file("/boot/limine/limine-bios.bin", bios_boot,
                           "failed to write /boot/limine/limine-bios.bin")) {
        return false;
    }
    if (!write_module_file("/EFI/BOOT/BOOTX64.EFI", uefi,
                           "failed to write /EFI/BOOT/BOOTX64.EFI")) {
        return false;
    }

    if (!write_boot_code(device, (const uint8_t *)bios_boot->address,
                         (size_t)bios_boot->size)) {
        return false;
    }
    if (!block_flush(device)) {
        set_error("failed to flush the disk cache");
        return false;
    }
    set_error("");
    return true;
}

/* ------------------------------------------------------------------------ */
/* Extra data files: everything the project keeps in its files\ folder        */
/* ------------------------------------------------------------------------ */

/*
 * 'easyos build' packs every file under the project's files\ folder into
 * build\files.bin and carries it on the ISO as the Limine module
 * "easyos-files" (see the module_path lines of the default limine.conf).
 * The manifest layout is:
 *
 *   EASYOS-FILES 1\n
 *   <file count>\n
 *   then, per file:  <byte size>\n<relative path>\n<raw bytes>
 *
 * easyos_install_files(device) mounts the data partition of device (the
 * last FAT partition on a disk formatted by fs_format(), or the only
 * volume on a raw/single-partition disk) and writes those files there,
 * recreating the folder structure at the volume root (files\docs\a.txt
 * becomes /docs/a.txt). The installer template calls it right after
 * easyos_install(); on a two-partition disk this keeps the data files
 * away from the boot volume.
 */

#define EXTRA_FILES_TAG    "easyos-files"
#define EXTRA_FILES_SUFFIX "/files.bin"
#define EXTRA_FILES_MAGIC  "EASYOS-FILES 1"

static char g_install_files_error_buffer[FS_MAX_PATH + 64];
static const char *g_install_files_error = "";

const char *easyos_install_files_error(void) {
    return g_install_files_error != NULL ? g_install_files_error : "";
}

static void set_files_error(const char *message) {
    g_install_files_error = message;
}

/* Append text to the error buffer, truncating when it is full. */
static void append_files_error(char *buffer, size_t *position, size_t capacity,
                               const char *text) {
    size_t length = strlen(text);
    if (*position + length >= capacity) {
        length = (capacity > *position + 1) ? capacity - *position - 1 : 0;
    }
    memcpy(buffer + *position, text, length);
    *position += length;
    buffer[*position] = '\0';
}

static const char *files_write_error(const char *path) {
    char *buffer = g_install_files_error_buffer;
    size_t position = 0;
    append_files_error(buffer, &position, sizeof(buffer), "could not write ");
    append_files_error(buffer, &position, sizeof(buffer), path);
    append_files_error(buffer, &position, sizeof(buffer), " to the disk");
    return buffer;
}

/* Read one '\n'-terminated manifest line into buffer (NUL-terminated) and
 * advance *cursor past the newline. Returns false when the line does not
 * fit into buffer; callers reject empty/malformed lines themselves. */
static bool read_manifest_line(const char **cursor, const char *end,
                               char *buffer, size_t capacity) {
    const char *p = *cursor;
    size_t length = 0;
    bool fits = true;
    while (p < end && *p != '\n') {
        char character = *p++;
        if (length + 1 < capacity) {
            buffer[length++] = character;
        } else {
            fits = false;
        }
    }
    buffer[length] = '\0';
    if (p < end) {
        p++; /* skip the '\n' terminator */
    }
    *cursor = p;
    return fits;
}

/* Parse a decimal number; rejects signs, spaces and overflow. */
static bool parse_manifest_number(const char *text, uint64_t *out) {
    if (*text == '\0') {
        return false;
    }
    uint64_t value = 0;
    for (const char *p = text; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') {
            return false;
        }
        uint64_t digit = (uint64_t)(*p - '0');
        if (value > (UINT64_MAX - digit) / 10u) {
            return false;
        }
        value = value * 10u + digit;
    }
    *out = value;
    return true;
}

/* A manifest path must be relative, fit the guest target buffer and carry
 * no ".." segments. */
static bool manifest_path_ok(const char *path) {
    if (path[0] == '\0' || path[0] == '/' ||
        strlen(path) > FS_MAX_PATH - 2u) {
        return false;
    }
    for (const char *p = path; *p != '\0'; p++) {
        if (p[0] == '.' && p[1] == '.' &&
            (p == path || p[-1] == '/') &&
            (p[2] == '\0' || p[2] == '/')) {
            return false;
        }
    }
    return true;
}

/* Create every directory leading up to the file name in path
 * ("/dir/sub/file.txt" ensures "/dir" and "/dir/sub" exist). */
static bool ensure_directory_chain(char *path) {
    for (char *p = path; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\0';
            if (path[0] != '\0' && !ensure_directory(path)) {
                return false;
            }
            *p = '/';
        }
    }
    return true;
}

int easyos_install_files(struct block_device *device) {
    set_files_error("");

    const struct limine_module_response *response = module_request.response;
    const struct limine_file *file =
        pick_module(response, EXTRA_FILES_TAG, EXTRA_FILES_SUFFIX);
    if (file == NULL) {
        /* No extra-files module: a project without a files\ folder, or a
         * refresh install from a disk that carries none. Not an error. */
        return 0;
    }

    if (device == NULL || device->read == NULL || device->write == NULL) {
        set_files_error("no writable disk to install the data files on");
        return -1;
    }
    if (!fs_mount(device)) {
        set_files_error("could not mount the data partition of the disk");
        return -1;
    }
    if (fs_is_read_only()) {
        set_files_error("the mounted filesystem is read-only");
        return -1;
    }

    const char *cursor = (const char *)file->address;
    const char *end = cursor + file->size;

    char line[FS_MAX_PATH];
    if (!read_manifest_line(&cursor, end, line, sizeof(line)) ||
        strcmp(line, EXTRA_FILES_MAGIC) != 0) {
        set_files_error("the easyos-files module is malformed");
        return -1;
    }

    uint64_t count = 0;
    if (!read_manifest_line(&cursor, end, line, sizeof(line)) ||
        !parse_manifest_number(line, &count) || count > 0x7FFFFFFFu) {
        set_files_error("the easyos-files module is malformed");
        return -1;
    }

    for (uint64_t index = 0; index < count; index++) {
        uint64_t size = 0;
        if (!read_manifest_line(&cursor, end, line, sizeof(line)) ||
            !parse_manifest_number(line, &size)) {
            set_files_error("the easyos-files module is malformed");
            return -1;
        }
        if (!read_manifest_line(&cursor, end, line, sizeof(line)) ||
            !manifest_path_ok(line)) {
            set_files_error("the easyos-files module is malformed");
            return -1;
        }

        /* Target: '/' + the manifest path (the host keeps paths <= 254
         * bytes, so the target always fits FS_MAX_PATH). */
        char target[FS_MAX_PATH];
        size_t path_length = strlen(line);
        target[0] = '/';
        memcpy(target + 1, line, path_length);
        target[path_length + 1] = '\0';

        const char *data = cursor;
        if ((uint64_t)(end - data) < size) {
            set_files_error("the easyos-files module is malformed");
            return -1;
        }
        if (!ensure_directory_chain(target)) {
            set_files_error("could not create a folder on the disk");
            return -1;
        }
        if (!fs_write_file(target, data, (size_t)size)) {
            set_files_error(files_write_error(target));
            return -1;
        }
        cursor += size;
    }

    set_files_error("");
    return (int)count;
}
