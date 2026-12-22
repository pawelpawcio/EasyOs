/*
 * easyOs - minimal ATA PIO driver for the primary IDE bus.
 *
 * The driver polls the status register instead of using IRQ14, so it works
 * before any IDT or PIC setup. It supports one or two disks (master/slave),
 * 512-byte sectors and LBA28 addressing, which covers disks up to 128 GiB.
 * Both reads and writes are implemented (PIO, LBA28), with an explicit
 * FLUSH CACHE hook used by block_flush().
 */
#include <easyos/ata.h>
#include <easyos/cpu.h>
#include <easyos/string.h>

#define ATA_PRIMARY_IO   0x1F0
#define ATA_PRIMARY_CTRL 0x3F6

#define ATA_REG_DATA      0
#define ATA_REG_ERROR     1
#define ATA_REG_SECCOUNT  2
#define ATA_REG_LBA_LO    3
#define ATA_REG_LBA_MID   4
#define ATA_REG_LBA_HI    5
#define ATA_REG_DRIVE     6
#define ATA_REG_STATUS    7
#define ATA_REG_COMMAND   7

#define ATA_SR_BSY  0x80
#define ATA_SR_DRDY 0x40
#define ATA_SR_DF   0x20
#define ATA_SR_DRQ  0x08
#define ATA_SR_ERR  0x01

#define ATA_CMD_READ_SECTORS  0x20
#define ATA_CMD_WRITE_SECTORS 0x30
#define ATA_CMD_CACHE_FLUSH   0xE7
#define ATA_CMD_IDENTIFY      0xEC

#define ATA_MAX_LBA28 0x0FFFFFFFu

static struct block_device g_disks[2];
static char g_models[2][41];
static int g_disk_count;

static uint8_t ata_status(void) {
    return inb(ATA_PRIMARY_IO + ATA_REG_STATUS);
}

/* Reading the alternate status port four times gives the legacy 400 ns delay. */
static void ata_delay(void) {
    (void)inb(ATA_PRIMARY_CTRL);
    (void)inb(ATA_PRIMARY_CTRL);
    (void)inb(ATA_PRIMARY_CTRL);
    (void)inb(ATA_PRIMARY_CTRL);
}

static bool ata_wait_not_busy_limit(uint32_t spins) {
    for (uint32_t spin = 0; spin < spins; spin++) {
        uint8_t status = ata_status();
        if (status == 0xFFu) {
            return false; /* floating bus: no controller */
        }
        if ((status & ATA_SR_BSY) == 0) {
            return true;
        }
        cpu_pause();
    }
    return false;
}

static bool ata_wait_not_busy(void) {
    return ata_wait_not_busy_limit(1000000u);
}

static bool ata_wait_drq(void) {
    for (uint32_t spin = 0; spin < 1000000u; spin++) {
        uint8_t status = ata_status();
        if ((status & ATA_SR_BSY) == 0) {
            if (status & (ATA_SR_ERR | ATA_SR_DF)) {
                return false;
            }
            if (status & ATA_SR_DRQ) {
                return true;
            }
        }
        cpu_pause();
    }
    return false;
}

static void ata_select(uint8_t slave, uint32_t lba) {
    outb(ATA_PRIMARY_IO + ATA_REG_DRIVE,
         (uint8_t)(0xE0u | ((slave != 0) ? 0x10u : 0u) | ((lba >> 24) & 0x0Fu)));
    ata_delay();
}

static void ata_trim_model(const uint16_t identify[256], char out[41]) {
    char raw[41];
    size_t position = 0;
    for (size_t word = 27; word <= 46 && position < 40; word++) {
        char high = (char)(identify[word] >> 8);
        char low = (char)(identify[word] & 0xFF);
        raw[position++] = high;
        if (position < 40) {
            raw[position++] = low;
        }
    }
    raw[position] = '\0';

    size_t start = 0;
    while (raw[start] == ' ') {
        start++;
    }
    size_t end = position;
    while (end > start && raw[end - 1] == ' ') {
        end--;
    }

    size_t length = end - start;
    for (size_t i = 0; i < length; i++) {
        out[i] = raw[start + i];
    }
    out[length] = '\0';
}

/* Probe one drive with IDENTIFY DEVICE. */
static bool ata_identify(uint8_t slave, uint32_t *sector_count,
                         char model[41]) {
    ata_select(slave, 0);
    outb(ATA_PRIMARY_IO + ATA_REG_SECCOUNT, 0);
    outb(ATA_PRIMARY_IO + ATA_REG_LBA_LO, 0);
    outb(ATA_PRIMARY_IO + ATA_REG_LBA_MID, 0);
    outb(ATA_PRIMARY_IO + ATA_REG_LBA_HI, 0);
    outb(ATA_PRIMARY_IO + ATA_REG_COMMAND, ATA_CMD_IDENTIFY);
    ata_delay();

    uint8_t status = ata_status();
    if (status == 0) {
        return false; /* no drive on this position */
    }
    if (!ata_wait_not_busy()) {
        return false;
    }
    /* Non-zero LBA mid/high means ATAPI or SATA, not a plain ATA disk. */
    if (inb(ATA_PRIMARY_IO + ATA_REG_LBA_MID) != 0
     || inb(ATA_PRIMARY_IO + ATA_REG_LBA_HI) != 0) {
        return false;
    }
    if (!ata_wait_drq()) {
        return false;
    }

    uint16_t identify[256];
    for (size_t i = 0; i < 256; i++) {
        identify[i] = inw(ATA_PRIMARY_IO + ATA_REG_DATA);
    }

    uint32_t lba28 = ((uint32_t)identify[61] << 16) | identify[60];
    if (lba28 == 0) {
        return false;
    }
    if (lba28 > ATA_MAX_LBA28) {
        lba28 = ATA_MAX_LBA28;
    }
    *sector_count = lba28;
    ata_trim_model(identify, model);
    return true;
}

static bool ata_read(struct block_device *device, uint64_t lba, uint32_t count,
                     void *buffer) {
    if (device == NULL || buffer == NULL) {
        return false;
    }
    uint8_t slave = (uint8_t)(uintptr_t)device->context;
    uint8_t *destination = (uint8_t *)buffer;

    while (count > 0) {
        if (lba > ATA_MAX_LBA28) {
            return false;
        }
        uint32_t batch = count > 255u ? 255u : count;

        if (!ata_wait_not_busy()) {
            return false;
        }
        ata_select(slave, (uint32_t)lba);
        outb(ATA_PRIMARY_IO + ATA_REG_SECCOUNT, (uint8_t)batch);
        outb(ATA_PRIMARY_IO + ATA_REG_LBA_LO, (uint8_t)(lba & 0xFFu));
        outb(ATA_PRIMARY_IO + ATA_REG_LBA_MID, (uint8_t)((lba >> 8) & 0xFFu));
        outb(ATA_PRIMARY_IO + ATA_REG_LBA_HI, (uint8_t)((lba >> 16) & 0xFFu));
        outb(ATA_PRIMARY_IO + ATA_REG_COMMAND, ATA_CMD_READ_SECTORS);

        for (uint32_t sector = 0; sector < batch; sector++) {
            ata_delay();
            if (!ata_wait_drq()) {
                return false;
            }
            for (size_t word = 0; word < 256; word++) {
                uint16_t value = inw(ATA_PRIMARY_IO + ATA_REG_DATA);
                destination[word * 2] = (uint8_t)(value & 0xFFu);
                destination[word * 2 + 1] = (uint8_t)(value >> 8);
            }
            destination += 512;
        }

        lba += batch;
        count -= batch;
    }
    return true;
}

static bool ata_flush(struct block_device *device) {
    if (device == NULL) {
        return false;
    }
    uint8_t slave = (uint8_t)(uintptr_t)device->context;
    if (!ata_wait_not_busy()) {
        return false;
    }
    ata_select(slave, 0);
    ata_delay();
    outb(ATA_PRIMARY_IO + ATA_REG_COMMAND, ATA_CMD_CACHE_FLUSH);
    ata_delay();
    /* FLUSH CACHE waits for the host to commit dirty data, which can take
     * much longer than a normal command on a slow or large disk. */
    if (!ata_wait_not_busy_limit(200000000u)) {
        return false;
    }
    uint8_t status = ata_status();
    return (status & (ATA_SR_ERR | ATA_SR_DF)) == 0;
}

static bool ata_write(struct block_device *device, uint64_t lba, uint32_t count,
                      const void *buffer) {
    if (device == NULL || buffer == NULL) {
        return false;
    }
    uint8_t slave = (uint8_t)(uintptr_t)device->context;
    const uint8_t *source = (const uint8_t *)buffer;

    while (count > 0) {
        if (lba > ATA_MAX_LBA28) {
            return false;
        }
        uint32_t batch = count > 255u ? 255u : count;

        /* Both waits can outlast a normal command: a slow host may hold BSY
         * for millions of spins while committing (see ata_flush()). */
        if (!ata_wait_not_busy_limit(200000000u)) {
            return false;
        }
        ata_select(slave, (uint32_t)lba);
        outb(ATA_PRIMARY_IO + ATA_REG_SECCOUNT, (uint8_t)batch);
        outb(ATA_PRIMARY_IO + ATA_REG_LBA_LO, (uint8_t)(lba & 0xFFu));
        outb(ATA_PRIMARY_IO + ATA_REG_LBA_MID, (uint8_t)((lba >> 8) & 0xFFu));
        outb(ATA_PRIMARY_IO + ATA_REG_LBA_HI, (uint8_t)((lba >> 16) & 0xFFu));
        outb(ATA_PRIMARY_IO + ATA_REG_COMMAND, ATA_CMD_WRITE_SECTORS);

        for (uint32_t sector = 0; sector < batch; sector++) {
            ata_delay();
            if (!ata_wait_drq()) {
                return false;
            }
            for (size_t word = 0; word < 256; word++) {
                uint16_t value = (uint16_t)((uint16_t)source[word * 2]
                              | ((uint16_t)source[word * 2 + 1] << 8));
                outw(ATA_PRIMARY_IO + ATA_REG_DATA, value);
            }
            source += 512;
            /* Wait for the host to commit the sector. A slow host can hold
             * BSY for far longer than a normal command while committing the
             * first write to a freshly allocated region (observed: millions
             * of spins, while the data is still committed correctly), so the
             * same generous limit as FLUSH CACHE is used here. A short
             * limit would report a false write failure. */
            if (!ata_wait_not_busy_limit(200000000u)) {
                return false;
            }
            uint8_t status = ata_status();
            if ((status & (ATA_SR_ERR | ATA_SR_DF)) != 0) {
                return false;
            }
        }

        lba += batch;
        count -= batch;
    }
    return true;
}

bool ata_init(void) {
    static const char *const names[2] = { "ata0", "ata1" };
    g_disk_count = 0;

    for (int drive = 0; drive < 2; drive++) {
        uint32_t sectors = 0;
        char model[41] = "";
        if (!ata_identify((uint8_t)drive, &sectors, model)) {
            continue;
        }

        struct block_device *device = &g_disks[g_disk_count];
        memset(device, 0, sizeof(*device));
        device->name = names[g_disk_count];
        device->sector_size = 512;
        device->sector_count = sectors;
        device->read = ata_read;
        device->write = ata_write;
        device->flush = ata_flush;
        device->context = (void *)(uintptr_t)(unsigned)drive;

        for (size_t i = 0; i < sizeof(model); i++) {
            g_models[g_disk_count][i] = model[i];
            if (model[i] == '\0') {
                break;
            }
        }
        g_models[g_disk_count][40] = '\0';

        g_disk_count++;
    }
    return g_disk_count > 0;
}

int ata_disk_count(void) {
    return g_disk_count;
}

struct block_device *ata_disk(int index) {
    if (index < 0 || index >= g_disk_count) {
        return NULL;
    }
    return &g_disks[index];
}

const char *ata_model(int index) {
    if (index < 0 || index >= g_disk_count) {
        return "";
    }
    return g_models[index];
}
