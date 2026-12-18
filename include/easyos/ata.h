/* easyOs - minimal ATA PIO driver for the primary IDE bus. */
#ifndef EASYOS_ATA_H
#define EASYOS_ATA_H

#include <easyos/block.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Probe the primary IDE bus (master and slave). Safe to call more than once;
 * every call re-probes the hardware. Returns true when at least one ATA disk
 * was found. The returned block devices support PIO LBA28 reads and writes;
 * their flush hook issues FLUSH CACHE via block_flush().
 */
bool ata_init(void);

int ata_disk_count(void);

/* Block device for disk 0 or 1, or NULL when the index is out of range. */
struct block_device *ata_disk(int index);

/* Model string reported by IDENTIFY ("" when unknown). */
const char *ata_model(int index);

#ifdef __cplusplus
}
#endif

#endif /* EASYOS_ATA_H */
