#include "drivers/ata.h"

#include "abi/errno.h"
#include "drivers/scsi.h"
#include "lib/kprintf.h"

#define ATTEMPTS 3 /* to read or write */

#define SMALLEST_SECTOR 512
#define LARGEST_SECTOR  4096

/* --- Hard disks ------------------------------------------------------------ */

static int transfer_all(struct ata_drive *drive, uint64_t sector, uint8_t *buffer, size_t count,
                        bool write)
{
    size_t most = ATA_MAX_TRANSFER / drive->device.sector_size;
    while (count > 0) {
        size_t chunk = count < most ? count : most;
        int error = -EIO;
        for (int i = 0; i < ATTEMPTS && error; i++)
            error = drive->operations->transfer(drive, sector, buffer, chunk, write, i > 0);
        if (error) {
            kprintf("block: %s: cannot %s sectors %lu to %lu\n", drive->device.name,
                    write ? "write" : "read", sector, sector + chunk - 1);
            return error;
        }
        sector += chunk;
        buffer += chunk * drive->device.sector_size;
        count -= chunk;
    }
    return 0;
}

static int disk_read(struct block_device *device, uint64_t sector, void *buffer, size_t count)
{
    return transfer_all((struct ata_drive *)device, sector, buffer, count, false);
}

static int disk_write(struct block_device *device, uint64_t sector, const void *buffer,
                      size_t count)
{
    return transfer_all((struct ata_drive *)device, sector, (uint8_t *)buffer, count, true);
}

static int disk_flush(struct block_device *device)
{
    struct ata_drive *drive = (struct ata_drive *)device;
    int error = drive->can_flush ? drive->operations->run(drive, ATA_FLUSH) : 0;
    if (error)
        kprintf("block: %s: cannot flush the write cache\n", device->name);
    return error;
}

static const struct block_operations disk_operations = {
    .read = disk_read,
    .write = disk_write,
    .flush = disk_flush,
};

/* --- Optical drives -------------------------------------------------------- */

/* They understand the commands of SCSI. */
static int64_t run_scsi(struct scsi_drive *scsi, const uint8_t command[SCSI_COMMAND_SIZE],
                        uint8_t *buffer, size_t size, bool write, bool dma,
                        uint8_t sense[SCSI_SENSE_SIZE])
{
    struct ata_drive *drive = (struct ata_drive *)scsi;
    (void)write; /* nothing writes to optical drives */
    int error = drive->operations->run_packet(drive, command, buffer, size, dma, sense);
    return error ? error : (int64_t)size;
}

static const struct scsi_operations scsi_operations = { .run = run_scsi };

/* --- Descriptions ---------------------------------------------------------- */

/* The text is padded with blanks and has the two bytes of each word swapped. */
static void copy_model(char *model, const uint16_t *words)
{
    size_t length = 0;
    for (size_t i = 0; i < DISK_MODEL_SIZE - 1; i++) {
        char c = (char)(i % 2 ? words[i / 2] : words[i / 2] >> 8);
        model[i] = c >= ' ' && c <= '~' ? c : ' ';
        if (model[i] != ' ')
            length = i + 1;
    }
    model[length] = '\0';
}

static bool set_up_disk(struct ata_drive *drive, const uint16_t words[ATA_IDENTITY_WORDS])
{
    struct block_device *device = &drive->device;
    device->operations = &disk_operations;
    device->sector_size = SMALLEST_SECTOR;
    if ((words[106] & 0xD000) == 0x5000)
        device->sector_size = 2 * (words[117] | (uint32_t)words[118] << 16);
    device->sectors = words[60] | (uint64_t)words[61] << 16;
    drive->extended = (words[83] & 0xC400) == 0x4400;
    if (drive->extended)
        device->sectors = words[100] | (uint64_t)words[101] << 16 | (uint64_t)words[102] << 32 |
                          (uint64_t)words[103] << 48;
    drive->can_flush = (words[83] & 0xD000) == 0x5000;

    bool has_lba = words[49] & 0x0200;
    return has_lba && device->sectors > 0 && device->sector_size >= SMALLEST_SECTOR &&
           device->sector_size <= LARGEST_SECTOR &&
           (device->sector_size & (device->sector_size - 1)) == 0;
}

static bool set_up_optical(struct ata_drive *drive, const uint16_t words[ATA_IDENTITY_WORDS])
{
    enum { DEVICE_TYPE_OPTICAL = 5 };
    drive->scsi.operations = &scsi_operations;
    scsi_set_up_optical(&drive->scsi);
    return (words[0] >> 8 & 0x1F) == DEVICE_TYPE_OPTICAL;
}

bool ata_set_up(struct ata_drive *drive, enum disk_type type,
                const uint16_t words[ATA_IDENTITY_WORDS])
{
    drive->device.type = type;
    copy_model(drive->device.model, &words[27]);
    return type == DISK_OPTICAL ? set_up_optical(drive, words) : set_up_disk(drive, words);
}

bool ata_needs_extended(uint64_t sector, size_t count)
{
    return sector + count > 1ul << 28;
}

void ata_register(struct ata_drive *drive, const char *driver, const char *remark)
{
    struct block_device *device = &drive->device;
    if (device->type == DISK_HARD)
        kprintf("%s: %s: %s, %lu MiB%s\n", driver, device->name, device->model,
                device->sectors * device->sector_size >> 20, remark);
    else
        kprintf("%s: %s: %s, optical drive%s\n", driver, device->name, device->model, remark);
    block_register(device);
}
