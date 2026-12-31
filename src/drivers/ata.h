#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drivers/block.h"
#include "drivers/scsi.h"
#include "proc/mutex.h"

/*
 * What IDE and SATA drives have in common: they understand the same commands and describe
 * themselves in the same way. The drivers for the two kinds of controllers only have to get the
 * commands and the data to where they belong.
 */

#define ATA_READ_DMA           0xC8
#define ATA_READ_DMA_EXTENDED  0x25 /* with sector numbers of 48 bits */
#define ATA_WRITE_DMA          0xCA
#define ATA_WRITE_DMA_EXTENDED 0x35
#define ATA_STANDBY            0xE0 /* stop turning, until the next command that needs it */
#define ATA_FLUSH              0xE7
#define ATA_IDENTIFY           0xEC
#define ATA_PACKET             0xA0
#define ATA_IDENTIFY_PACKET    0xA1

#define ATA_STATUS_ERROR 0x01
#define ATA_STATUS_DATA  0x08 /* ready to transfer data */
#define ATA_STATUS_FAULT 0x20
#define ATA_STATUS_BUSY  0x80 /* the other bits have no meaning */

#define ATA_DRIVE_LBA 0x40 /* in the register that selects a drive */

/* For ATA_PACKET. */
#define ATA_FEATURE_DMA       0x01
#define ATA_FEATURE_TO_MEMORY 0x04 /* only if the drive wants to know that */
#define ATA_MAX_PACKET_BLOCK  0xF800 /* how much the drive may send at a time without DMA */

/* How much a command may transfer, so that others get their turn. */
#define ATA_MAX_TRANSFER 0x10000

/* How long a command may take, in milliseconds. A disk may need long to start turning. */
#define ATA_TIMEOUT 30000

/* The description of a drive consists of this many words. */
#define ATA_IDENTITY_WORDS 256

/* The size of a command for an optical drive. Most only want the first 12 bytes. */
#define ATA_PACKET_SIZE SCSI_COMMAND_SIZE

struct ata_drive;

/* What the driver of a controller implements. Each of these is one attempt, and if it fails,
 * the drive must be ready for another one after that. They return 0 or -EIO. */
struct ata_operations {
    /* Read or write sectors of a disk, with at most ATA_MAX_TRANSFER bytes. `retry` is set if
     * that has failed before. */
    int (*transfer)(struct ata_drive *drive, uint64_t sector, uint8_t *buffer, size_t count,
                    bool write, bool retry);

    /* Run a command that transfers nothing. */
    int (*run)(struct ata_drive *drive, uint8_t command);

    /* Send a command to an optical drive, and read exactly `size` bytes of reply. Use DMA only
     * if `dma` is set. If the command fails, store the reply to scsi_request_sense; if that
     * fails as well, store zeros. */
    int (*run_packet)(struct ata_drive *drive, const uint8_t packet[ATA_PACKET_SIZE],
                      uint8_t *buffer, size_t size, bool dma, uint8_t sense[SCSI_SENSE_SIZE]);
};

struct ata_drive {
    union {
        struct block_device device; /* must come first */
        struct scsi_drive scsi;     /* for an optical drive, and starts with the same */
    };
    const struct ata_operations *operations;
    bool extended; /* a disk that understands sector numbers of 48 bits */
    bool can_flush;
    struct mutex mutex; /* for a disk, held during a command, and by ata_stop() */
    struct ata_drive *next; /* in the list of all disks */
};

/* Fill in what a drive says about itself, in reply to ATA_IDENTIFY or, for an optical one,
 * ATA_IDENTIFY_PACKET. Returns false if it is one that we cannot use. */
bool ata_set_up(struct ata_drive *drive, enum disk_type type,
                const uint16_t words[ATA_IDENTITY_WORDS]);

/* Whether a transfer needs a command with sector numbers of 48 bits. */
bool ata_needs_extended(uint64_t sector, size_t count);

/* Report a drive in the name of the driver, with an additional remark, and register it. */
void ata_register(struct ata_drive *drive, const char *driver, const char *remark);

/* Before the computer is switched off: let the hard disks prepare for that, as otherwise they
 * count it as a power failure. Whoever uses one of them after that has to wait until
 * ata_resume(), which is for the case that the computer is still on. */
void ata_stop(void);
void ata_resume(void);
