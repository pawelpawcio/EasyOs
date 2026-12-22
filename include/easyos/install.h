/*
 * easyOs - install the running system onto a formatted disk.
 *
 * easyos_install() writes the files carried as Limine modules (the running
 * kernel ELF, the Limine BIOS stage, the UEFI loader, the Limine config and
 * the disk boot blob) to a disk formatted with fs_format(), then installs
 * the Limine BIOS boot code in the MBR and at LBA 8. The result boots in
 * QEMU (BIOS or UEFI) directly from the disk.
 *
 * The Limine configuration in this repository lists those files in
 * module_path lines, so the same function can also reinstall from a disk
 * that was installed earlier.
 */
#ifndef EASYOS_INSTALL_H
#define EASYOS_INSTALL_H

#include <stdbool.h>

#include <easyos/block.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Install EasyOs on device (the whole disk, not a partition). The disk must
 * have been formatted by fs_format() (MBR + boot + data partitions, or the
 * legacy single-partition layout) or already contain such an EasyOs layout.
 * The boot files are written to the boot partition (the first FAT partition,
 * fs_mount_boot()), leaving the data partition untouched. The current kernel
 * must have been booted by Limine with this repository's limine.conf modules.
 * Returns true on success; see easyos_install_error() for the failure reason.
 */
bool easyos_install(struct block_device *device);

/* Human-readable reason for the last easyos_install() failure (never NULL). */
const char *easyos_install_error(void);

/*
 * Install the extra data files carried as the Limine module "easyos-files"
 * (packed from the project's files\ folder by 'easyos build') onto the data
 * partition of device, recreating the folder structure at the volume root
 * (files\docs\a.txt becomes /docs/a.txt). The data partition (fs_mount()'s
 * choice: the last FAT partition on an fs_format() disk, the only volume on
 * a raw/single-partition disk) is mounted by this function, so call this
 * after easyos_install() when the disk should also receive the project's
 * data files.
 *
 * When the boot media carries no such module - a project without a files\
 * folder, or a refresh install from a disk that stores none - nothing is
 * written and 0 is returned; that is not an error.
 * Returns the number of files written, or -1 on failure; see
 * easyos_install_files_error() for the reason.
 */
int easyos_install_files(struct block_device *device);

/* Human-readable reason for the last easyos_install_files() failure
 * (never NULL). */
const char *easyos_install_files_error(void);

#ifdef __cplusplus
}
#endif

#endif /* EASYOS_INSTALL_H */
