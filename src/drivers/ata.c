#include "drivers/ata.h"

#include "abi/errno.h"
#include "arch/x86_64/timer.h"
#include "lib/kprintf.h"
#include "proc/thread.h"

/* Commands of optical drives, which are those of SCSI. */
#define PACKET_TEST_UNIT_READY 0x00
#define PACKET_REQUEST_SENSE   0x03
#define PACKET_LOCK_MEDIUM     0x1E
#define PACKET_READ_CAPACITY   0x25
#define PACKET_READ            0xA8

/* The reason why one failed. */
#define SENSE_NOT_READY      0x02
#define SENSE_UNIT_ATTENTION 0x06 /* something has happened since the last command */
#define SENSE_STARTING_UP    0x04 /* these are additional codes, for details */
#define SENSE_DISC_CHANGED   0x28
#define SENSE_NO_DISC        0x3A

#define ATTEMPTS 3 /* to read or write */

/* In milliseconds, for a disc that has just been put in. */
#define DISC_TIMEOUT 15000
#define DISC_RECHECK 100

#define SMALLEST_SECTOR 512
#define LARGEST_SECTOR  4096
#define DISC_SECTOR     2048

const uint8_t ata_request_sense[ATA_PACKET_SIZE] = { PACKET_REQUEST_SENSE, [4] = ATA_SENSE_SIZE };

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

struct reason {
    uint8_t sense, additional;
};

static int run_packet(struct ata_drive *drive, const uint8_t packet[ATA_PACKET_SIZE],
                      uint8_t *buffer, size_t size, bool dma, struct reason *reason)
{
    uint8_t sense[ATA_SENSE_SIZE] = { 0 };
    int error = drive->operations->run_packet(drive, packet, buffer, size, dma, sense);
    reason->sense = error ? sense[2] & 0x0F : 0;
    reason->additional = error ? sense[12] : 0;
    return error;
}

static uint32_t read_big_endian(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 | (uint32_t)bytes[2] << 8 |
           bytes[3];
}

static void write_big_endian(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)(value >> 24);
    bytes[1] = (uint8_t)(value >> 16);
    bytes[2] = (uint8_t)(value >> 8);
    bytes[3] = (uint8_t)value;
}

static int optical_read(struct block_device *device, uint64_t sector, void *buffer, size_t count)
{
    struct ata_drive *drive = (struct ata_drive *)device;
    size_t most = ATA_MAX_TRANSFER / device->sector_size;
    uint8_t *target = buffer;
    while (count > 0) {
        size_t chunk = count < most ? count : most;
        uint8_t packet[ATA_PACKET_SIZE] = { PACKET_READ };
        write_big_endian(&packet[2], (uint32_t)sector);
        write_big_endian(&packet[6], (uint32_t)chunk);
        int error = -EIO;
        struct reason reason = { 0 };
        for (int i = 0; i < ATTEMPTS && error && reason.additional != SENSE_DISC_CHANGED; i++)
            error = run_packet(drive, packet, target, chunk * device->sector_size, i == 0,
                               &reason);
        if (error) {
            kprintf("block: %s: cannot read sectors %lu to %lu\n", device->name, sector,
                    sector + chunk - 1);
            return error;
        }
        sector += chunk;
        target += chunk * device->sector_size;
        count -= chunk;
    }
    return 0;
}

static int wait_for_disc(struct ata_drive *drive)
{
    static const uint8_t test_unit_ready[ATA_PACKET_SIZE] = { PACKET_TEST_UNIT_READY };
    uint64_t deadline = timer_ticks_after(DISC_TIMEOUT);
    while (timer_ticks() < deadline) {
        struct reason reason;
        if (run_packet(drive, test_unit_ready, NULL, 0, false, &reason) == 0)
            return 0;
        if (reason.sense == SENSE_NOT_READY && reason.additional == SENSE_NO_DISC)
            return -ENOMEDIUM;
        if (reason.sense == SENSE_NOT_READY && reason.additional == SENSE_STARTING_UP)
            thread_pause(DISC_RECHECK);
        else if (reason.sense != SENSE_UNIT_ATTENTION)
            return -EIO;
    }
    return -EIO;
}

static int optical_check_medium(struct block_device *device)
{
    static const uint8_t read_capacity[ATA_PACKET_SIZE] = { PACKET_READ_CAPACITY };
    struct ata_drive *drive = (struct ata_drive *)device;
    struct reason reason;
    uint8_t reply[8];
    int error = wait_for_disc(drive);
    if (!error)
        error = run_packet(drive, read_capacity, reply, sizeof(reply), false, &reason);
    if (error)
        return error;
    /* Some drives give the raw size of a sector here, but reads never return more than this. */
    device->sector_size = DISC_SECTOR;
    device->sectors = (uint64_t)read_big_endian(&reply[0]) + 1;
    return 0;
}

static void optical_lock_medium(struct block_device *device, bool locked)
{
    uint8_t packet[ATA_PACKET_SIZE] = { PACKET_LOCK_MEDIUM, [4] = locked };
    struct reason reason;
    /* The first attempt can fail because of something that happened before. Not every drive can
     * do this, but then there is nothing to be done about it. */
    for (int i = 0; i < ATTEMPTS; i++) {
        if (run_packet((struct ata_drive *)device, packet, NULL, 0, false, &reason) == 0)
            return;
    }
}

static const struct block_operations optical_operations = {
    .read = optical_read,
    .check_medium = optical_check_medium,
    .lock_medium = optical_lock_medium,
};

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
    struct block_device *device = &drive->device;
    device->operations = &optical_operations;
    device->sector_size = DISC_SECTOR;
    device->read_only = true;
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
