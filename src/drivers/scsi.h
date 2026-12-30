#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "drivers/block.h"

/*
 * Drives that understand SCSI commands: optical ones, whatever they are connected to, and disks
 * on USB. How the commands and the data get to a drive is up to the driver of what it is
 * connected to.
 */

/* Shorter commands are padded with zeros. */
#define SCSI_COMMAND_SIZE 16

/* The reason why a command has failed, which has to be asked for. */
#define SCSI_SENSE_SIZE 18
extern const uint8_t scsi_request_sense[SCSI_COMMAND_SIZE];

/* How much a command may transfer, so that others get their turn. */
#define SCSI_MAX_TRANSFER 0x10000

struct scsi_drive;

struct scsi_operations {
    /* Make one attempt at a command that transfers up to `size` bytes, to the drive if `write` is
     * set. Use DMA only if `dma` is set. Returns how many bytes there were, or -EIO. In that
     * case, store the reply to scsi_request_sense; if that fails as well, store zeros. The drive
     * must be ready for another command after that. */
    int64_t (*run)(struct scsi_drive *drive, const uint8_t command[SCSI_COMMAND_SIZE],
                   uint8_t *buffer, size_t size, bool write, bool dma,
                   uint8_t sense[SCSI_SENSE_SIZE]);

    /* As in struct block_operations. */
    void (*release)(struct scsi_drive *drive);
};

struct scsi_drive {
    struct block_device device; /* must come first */
    const struct scsi_operations *operations;
    bool can_flush;
};

/* Fill in what is the same for all optical drives. */
void scsi_set_up_optical(struct scsi_drive *drive);

/* Ask a drive what it is, and fill that in. This waits until a disk is ready. Returns 0, -EIO,
 * -ENOMEDIUM if it is a card reader without a card, or -ENODEV if it is something that we cannot
 * use. */
int scsi_set_up(struct scsi_drive *drive);
