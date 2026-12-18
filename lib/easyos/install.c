/*
 * easyOs - install the running system onto a formatted disk.
 *
 * easyos_install() writes the files carried as Limine modules (the running
 * kernel ELF, the Limine config and BIOS stage 3, the UEFI loader and the
 * host-generated BIOS boot blob) to a disk formatted with fs_format(), then
 * installs the Limine BIOS boot code in the MBR and at LBA 8. The result
 * boots in QEMU (BIOS or UEFI) directly from the disk.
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

    if (!fs_mount(device)) {
        set_error("disk has no FAT partition; format it with fs_format() first");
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
