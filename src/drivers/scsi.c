#include "drivers/scsi.h"

#include "abi/errno.h"
#include "arch/x86_64/timer.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "proc/thread.h"

#define COMMAND_TEST_UNIT_READY  0x00
#define COMMAND_REQUEST_SENSE    0x03
#define COMMAND_INQUIRY          0x12
#define COMMAND_MODE_SENSE       0x1A
#define COMMAND_START_STOP       0x1B
#define COMMAND_LOCK_MEDIUM      0x1E
#define COMMAND_READ_CAPACITY    0x25
#define COMMAND_READ             0x28
#define COMMAND_WRITE            0x2A
#define COMMAND_FLUSH            0x35
#define COMMAND_READ_EXTENDED    0x88 /* with sector numbers of 64 bits */
#define COMMAND_WRITE_EXTENDED   0x8A
#define COMMAND_CAPACITY_EXTENDED 0x9E
#define COMMAND_READ_OPTICAL     0xA8

#define CAPACITY_EXTENDED_ACTION 0x10 /* that command has several meanings */
#define START_MOTOR              0x01

/* The reason why one failed. */
#define SENSE_NOT_READY      0x02
#define SENSE_UNIT_ATTENTION 0x06 /* something has happened since the last command */
#define SENSE_STARTING_UP    0x04 /* these are additional codes, for details */
#define SENSE_DISC_CHANGED   0x28
#define SENSE_NO_DISC        0x3A
#define SENSE_WAITS_FOR_START 0x02 /* and this is a detail of SENSE_STARTING_UP */

#define ATTEMPTS 3 /* to read or write */

/* In milliseconds, for a disc that has just been put in or a disk that starts to turn. */
#define READY_TIMEOUT 15000
#define READY_RECHECK 100

#define SMALLEST_SECTOR 512
#define LARGEST_SECTOR  4096
#define DISC_SECTOR     2048

/* The reply to COMMAND_INQUIRY. */
#define INQUIRY_SIZE      36
#define INQUIRY_TEXT      8 /* the manufacturer and the name, padded with blanks */
#define INQUIRY_TEXT_SIZE 24
#define TYPE_DISK         0x00
#define TYPE_OPTICAL      0x05

/* The reply to COMMAND_MODE_SENSE: a header and then pages, each with a size. Some disks only
 * answer if exactly this is asked for, as others do it like that. */
#define MODE_ALL_PAGES       0x3F
#define MODE_SIZE            192
#define MODE_HEADER_SIZE     4
#define MODE_WRITE_PROTECTED 0x80 /* in byte 2 */
#define MODE_CACHE_PAGE      0x08
#define MODE_CACHE_ENABLED   0x04 /* in byte 2 of that page */

const uint8_t scsi_request_sense[SCSI_COMMAND_SIZE] = {
    COMMAND_REQUEST_SENSE, [4] = SCSI_SENSE_SIZE
};

/* --- Commands -------------------------------------------------------------- */

struct reason {
    uint8_t sense, additional, detail;
};

/* Returns how many bytes were transferred, or -EIO. */
static int64_t run(struct scsi_drive *drive, const uint8_t command[SCSI_COMMAND_SIZE],
                   uint8_t *buffer, size_t size, bool write, bool dma, struct reason *reason)
{
    uint8_t sense[SCSI_SENSE_SIZE] = { 0 };
    int64_t count = drive->operations->run(drive, command, buffer, size, write, dma, sense);
    *reason = (struct reason){ 0 };
    if (count < 0)
        *reason = (struct reason){ sense[2] & 0x0F, sense[12], sense[13] };
    return count;
}

/* Send a command with exactly this many bytes of reply. Returns 0 or -EIO. */
static int ask(struct scsi_drive *drive, const uint8_t command[SCSI_COMMAND_SIZE],
               uint8_t *reply, size_t size)
{
    struct reason reason;
    return run(drive, command, reply, size, false, false, &reason) == (int64_t)size ? 0 : -EIO;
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

/* --- Transfer -------------------------------------------------------------- */

static void make_transfer(uint8_t command[SCSI_COMMAND_SIZE], const struct block_device *device,
                          uint64_t sector, size_t count, bool write)
{
    memset(command, 0, SCSI_COMMAND_SIZE);
    if (sector + count > 1ul << 32) {
        command[0] = write ? COMMAND_WRITE_EXTENDED : COMMAND_READ_EXTENDED;
        write_big_endian(&command[2], (uint32_t)(sector >> 32));
        write_big_endian(&command[6], (uint32_t)sector);
        write_big_endian(&command[10], (uint32_t)count);
    } else if (device->type == DISK_OPTICAL) {
        command[0] = COMMAND_READ_OPTICAL;
        write_big_endian(&command[2], (uint32_t)sector);
        write_big_endian(&command[6], (uint32_t)count);
    } else {
        command[0] = write ? COMMAND_WRITE : COMMAND_READ;
        write_big_endian(&command[2], (uint32_t)sector);
        command[7] = (uint8_t)(count >> 8);
        command[8] = (uint8_t)count;
    }
}

static int transfer(struct block_device *device, uint64_t sector, uint8_t *buffer, size_t count,
                    bool write)
{
    size_t most = SCSI_MAX_TRANSFER / device->sector_size;
    while (count > 0) {
        size_t chunk = count < most ? count : most;
        size_t size = chunk * device->sector_size;
        uint8_t command[SCSI_COMMAND_SIZE];
        make_transfer(command, device, sector, chunk, write);
        bool done = false;
        struct reason reason = { 0 };
        for (int i = 0; i < ATTEMPTS && !done && reason.additional != SENSE_DISC_CHANGED; i++)
            done = run((struct scsi_drive *)device, command, buffer, size, write, i == 0,
                       &reason) == (int64_t)size;
        if (!done) {
            kprintf("block: %s: cannot %s sectors %lu to %lu\n", device->name,
                    write ? "write" : "read", sector, sector + chunk - 1);
            return -EIO;
        }
        sector += chunk;
        buffer += size;
        count -= chunk;
    }
    return 0;
}

static int read(struct block_device *device, uint64_t sector, void *buffer, size_t count)
{
    return transfer(device, sector, buffer, count, false);
}

static int write(struct block_device *device, uint64_t sector, const void *buffer, size_t count)
{
    return transfer(device, sector, (uint8_t *)buffer, count, true);
}

static int flush(struct block_device *device)
{
    static const uint8_t command[SCSI_COMMAND_SIZE] = { COMMAND_FLUSH };
    struct scsi_drive *drive = (struct scsi_drive *)device;
    if (!drive->can_flush)
        return 0;
    for (int i = 0; i < ATTEMPTS; i++) {
        if (ask(drive, command, NULL, 0) == 0)
            return 0;
    }
    kprintf("block: %s: cannot flush the write cache\n", device->name);
    return -EIO;
}

static void release(struct block_device *device)
{
    struct scsi_drive *drive = (struct scsi_drive *)device;
    if (drive->operations->release)
        drive->operations->release(drive);
}

/* --- Media ----------------------------------------------------------------- */

/* Returns 0, -ENOMEDIUM or -EIO. */
static int wait_until_ready(struct scsi_drive *drive)
{
    static const uint8_t test_unit_ready[SCSI_COMMAND_SIZE] = { COMMAND_TEST_UNIT_READY };
    static const uint8_t start[SCSI_COMMAND_SIZE] = { COMMAND_START_STOP, [4] = START_MOTOR };
    uint64_t deadline = timer_ticks_after(READY_TIMEOUT);
    int failures = 0; /* for other reasons than those that go away */
    while (timer_ticks() < deadline && failures < ATTEMPTS) {
        struct reason reason;
        if (run(drive, test_unit_ready, NULL, 0, false, false, &reason) == 0)
            return 0;
        if (reason.sense == SENSE_NOT_READY && reason.additional == SENSE_NO_DISC)
            return -ENOMEDIUM;
        if (reason.sense == SENSE_NOT_READY && reason.additional == SENSE_STARTING_UP) {
            if (reason.detail == SENSE_WAITS_FOR_START)
                ask(drive, start, NULL, 0);
            thread_pause(READY_RECHECK);
        } else if (reason.sense != SENSE_UNIT_ATTENTION) {
            failures++;
        }
    }
    return -EIO;
}

static int check_medium(struct block_device *device)
{
    static const uint8_t read_capacity[SCSI_COMMAND_SIZE] = { COMMAND_READ_CAPACITY };
    struct scsi_drive *drive = (struct scsi_drive *)device;
    uint8_t reply[8];
    int error = wait_until_ready(drive);
    if (!error)
        error = ask(drive, read_capacity, reply, sizeof(reply));
    if (error)
        return error;
    /* Some drives give the raw size of a sector here, but reads never return more than this. */
    device->sector_size = DISC_SECTOR;
    device->sectors = (uint64_t)read_big_endian(&reply[0]) + 1;
    return 0;
}

static void lock_medium(struct block_device *device, bool locked)
{
    const uint8_t command[SCSI_COMMAND_SIZE] = { COMMAND_LOCK_MEDIUM, [4] = locked };
    /* The first attempt can fail because of something that happened before. Not every drive can
     * do this, but then there is nothing to be done about it. */
    for (int i = 0; i < ATTEMPTS && !block_is_removed(device); i++) {
        if (ask((struct scsi_drive *)device, command, NULL, 0) == 0)
            return;
    }
}

/* --- Descriptions ---------------------------------------------------------- */

static const struct block_operations optical_operations = {
    .read = read,
    .check_medium = check_medium,
    .lock_medium = lock_medium,
    .release = release,
};

static const struct block_operations disk_operations = {
    .read = read,
    .write = write,
    .flush = flush,
    .release = release,
};

void scsi_set_up_optical(struct scsi_drive *drive)
{
    drive->device.type = DISK_OPTICAL;
    drive->device.operations = &optical_operations;
    drive->device.sector_size = DISC_SECTOR;
    drive->device.read_only = true;
}

/* Join the parts of the text, which are padded with blanks. */
static void copy_model(char *model, const uint8_t *text)
{
    size_t length = 0;
    for (size_t i = 0; i < INQUIRY_TEXT_SIZE && length < DISK_MODEL_SIZE - 1; i++) {
        char c = text[i] >= ' ' && text[i] <= '~' ? (char)text[i] : ' ';
        if (c != ' ' || (length > 0 && model[length - 1] != ' '))
            model[length++] = c;
    }
    while (length > 0 && model[length - 1] == ' ')
        length--;
    model[length] = '\0';
}

static int find_capacity(struct scsi_drive *drive)
{
    static const uint8_t read_capacity[SCSI_COMMAND_SIZE] = { COMMAND_READ_CAPACITY };
    static const uint8_t read_extended[SCSI_COMMAND_SIZE] = {
        COMMAND_CAPACITY_EXTENDED, CAPACITY_EXTENDED_ACTION, [13] = 32
    };
    struct block_device *device = &drive->device;
    uint8_t reply[32];
    int error = ask(drive, read_capacity, reply, 8);
    if (error)
        return error;
    uint64_t last = read_big_endian(&reply[0]);
    device->sector_size = read_big_endian(&reply[4]);
    if (last == UINT32_MAX) { /* it has more than fits in there */
        error = ask(drive, read_extended, reply, sizeof(reply));
        if (error)
            return error;
        last = (uint64_t)read_big_endian(&reply[0]) << 32 | read_big_endian(&reply[4]);
        device->sector_size = read_big_endian(&reply[8]);
    }
    device->sectors = last + 1;
    bool usable = device->sectors > 0 && device->sector_size >= SMALLEST_SECTOR &&
                  device->sector_size <= LARGEST_SECTOR &&
                  (device->sector_size & (device->sector_size - 1)) == 0;
    return usable ? 0 : -ENODEV;
}

/* Find out whether the disk can be written, and whether it has a cache for that. If it does not
 * say so, it can, and it has none. */
static void read_mode(struct scsi_drive *drive)
{
    static const uint8_t mode_sense[SCSI_COMMAND_SIZE] = {
        COMMAND_MODE_SENSE, [2] = MODE_ALL_PAGES, [4] = MODE_SIZE
    };
    uint8_t reply[MODE_SIZE] = { 0 };
    struct reason reason;
    int64_t received = run(drive, mode_sense, reply, sizeof(reply), false, false, &reason);
    if (received < MODE_HEADER_SIZE)
        return;
    drive->device.read_only = reply[2] & MODE_WRITE_PROTECTED;

    size_t end = (size_t)reply[0] + 1 < (size_t)received ? (size_t)reply[0] + 1
                                                         : (size_t)received;
    for (size_t page = MODE_HEADER_SIZE + (size_t)reply[3]; page + 2 < end;
         page += 2 + (size_t)reply[page + 1]) {
        if ((reply[page] & 0x3F) == MODE_CACHE_PAGE)
            drive->can_flush = reply[page + 2] & MODE_CACHE_ENABLED;
    }
}

int scsi_set_up(struct scsi_drive *drive)
{
    static const uint8_t inquiry[SCSI_COMMAND_SIZE] = { COMMAND_INQUIRY, [4] = INQUIRY_SIZE };
    uint8_t reply[INQUIRY_SIZE];
    int error = -EIO;
    for (int i = 0; i < ATTEMPTS && error; i++)
        error = ask(drive, inquiry, reply, sizeof(reply));
    if (error)
        return error;
    copy_model(drive->device.model, &reply[INQUIRY_TEXT]);
    if (reply[0] == TYPE_OPTICAL) {
        scsi_set_up_optical(drive);
        return 0;
    }
    if (reply[0] != TYPE_DISK)
        return -ENODEV;
    drive->device.type = DISK_HARD;
    drive->device.operations = &disk_operations;
    error = wait_until_ready(drive);
    if (!error)
        error = find_capacity(drive);
    if (!error)
        read_mode(drive);
    return error;
}
