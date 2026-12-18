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
 * have been formatted by fs_format() (MBR + FAT16 partition) or already
 * contain such an EasyOs layout. The current kernel must have been booted by
 * Limine with this repository's limine.conf modules.
 * Returns true on success; see easyos_install_error() for the failure reason.
 */
bool easyos_install(struct block_device *device);

/* Human-readable reason for the last easyos_install() failure (never NULL). */
const char *easyos_install_error(void);

#ifdef __cplusplus
}
#endif

#endif /* EASYOS_INSTALL_H */
