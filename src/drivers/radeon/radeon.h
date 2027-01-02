#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/pci.h"
#include "drivers/gpu.h"
#include "drivers/screen.h"

/*
 * Radeon HD 4850 and the other cards with the same chip, the RV770. It consists of these parts:
 *
 *   card.c      finding cards, setting up the chip, and resetting it when it hangs
 *   memory.c    who uses which memory of the card, and what it can see of that of the computer
 *   commands.c  the ring through which the card gets its commands, and copying with it
 *   shaders.c   the programs that the card runs for every vertex and pixel
 *   draw.c      images, textures and triangles
 *
 * The firmware has started the card and shows a picture with it, and that stays as it is: the
 * card draws into memory that the picture does not use, and the result is copied from there, back to
 * the computer, or into the picture for the desktop. Nothing but its identification and the size of
 * its memory is touched until a program wants to draw.
 *
 * Addresses of the card are those that it uses itself, unless something else is said. Its own
 * memory is somewhere among them, and so are some page frames of the computer.
 */

/* Memory of the computer that the card can access. */
struct radeon_buffer {
    void *data; /* NULL if there is none yet */
    uint64_t address;
    uint32_t size;
};

struct radeon_area; /* a used part of the memory of the card */

struct radeon {
    struct gpu_card card; /* must be first */
    struct pci_function function;
    const char *name;
    volatile uint32_t *registers;
    uint64_t window_address, window_size; /* where the processor can access its memory */

    enum radeon_state {
        RADEON_UNTOUCHED,
        RADEON_RUNNING,
        RADEON_HANGING, /* it can be started again */
        RADEON_BROKEN,
    } state;
    unsigned starts; /* what is from before the last one is lost */
    unsigned hangs;
    uint32_t group_size; /* of bytes that are next to each other in the memory, 256 or 512 */

    /* memory.c */
    uint64_t memory_start, memory_size;
    uint64_t own_start, own_end;       /* what we use of it */
    uint64_t shared_start;             /* where it sees the memory of the computer */
    volatile uint64_t *shared_table;   /* which page frames these are */
    uint64_t unused_frame;             /* takes what goes to an address where there is nothing */
    struct radeon_area *areas;         /* sorted by address */
    struct radeon_buffer ring, fence, staging, vertices[2];

    /* commands.c */
    uint32_t write_index;    /* in the ring, where the next word goes */
    uint32_t last_number;    /* of what has been submitted */
    uint32_t staging_number; /* when the staging buffer is free again */

    /* shaders.c */
    uint64_t shaders; /* address */

    /* draw.c */
    unsigned next_vertices;
    uint32_t vertices_numbers[2]; /* when these buffers are free again */
};

/* --- card.c ---------------------------------------------------------------- */

/* Find a card that can be used. Needs pci_init(). */
void radeon_init(void);

/* Get it ready for commands, unless it is. Returns false if that is not possible. */
bool radeon_start(struct radeon *card);

uint32_t radeon_read(const struct radeon *card, uint32_t address);
void radeon_write(const struct radeon *card, uint32_t address, uint32_t value);

/* Wait at least this long. */
void radeon_pause(unsigned milliseconds);

/* Note that the card does not go on, and print what it is doing. */
void radeon_give_up(struct radeon *card, const char *what);

/* --- memory.c -------------------------------------------------------------- */

/* Find out what memory the card has, without changing anything. Returns NULL, or a problem. */
const char *radeon_look_at_memory(struct radeon *card);

/* Where a picture is for the card, or 0 if it is not in its memory. */
uint64_t radeon_find_picture(const struct radeon *card, const struct screen_picture *picture);

/* Let the card access the shared buffers, and forget who uses its memory. */
const char *radeon_start_memory(struct radeon *card);

/* Reserve memory of the card. Returns its address, a multiple of 4096, or 0 if there is no more. */
uint64_t radeon_allocate(struct radeon *card, uint64_t size);

/* Give it back. This waits until the card has carried out all commands, as they may need it. */
void radeon_free(struct radeon *card, uint64_t address);

/* --- commands.c ------------------------------------------------------------ */

/* Load the microcode, and have the card take commands. */
const char *radeon_start_commands(struct radeon *card);

/* Make sure that there is room for some words. Returns false if the card hangs. */
bool radeon_reserve(struct radeon *card, unsigned count);

/* Add a command. There must be room for one word more than those that are given. */
void radeon_emit(struct radeon *card, unsigned packet, const uint32_t *words, unsigned count);

/* Add a command that sets registers from some address on, for which two words more are needed. */
void radeon_emit_registers(struct radeon *card, uint32_t first, const uint32_t *values,
                           unsigned count);

#define RADEON_WORDS(...) \
    (const uint32_t[]){ __VA_ARGS__ }, sizeof((const uint32_t[]){ __VA_ARGS__ }) / sizeof(uint32_t)
#define RADEON_EMIT(card, packet, ...) radeon_emit(card, packet, RADEON_WORDS(__VA_ARGS__))
#define RADEON_SET(card, first, ...)   radeon_emit_registers(card, first, RADEON_WORDS(__VA_ARGS__))

/* Let the card carry out everything so far. Returns a number for radeon_wait(), or 0 if the card
 * hangs. */
uint32_t radeon_submit(struct radeon *card);

/* Wait until something that has been submitted is done. Returns false if the card hangs. */
bool radeon_wait(struct radeon *card, uint32_t number);

/* Whether the card has not finished everything that has been submitted. */
bool radeon_is_busy(const struct radeon *card);

/* Copy memory once everything so far is done. */
bool radeon_copy(struct radeon *card, uint64_t target, uint64_t source, uint32_t size);

/* A part of an image, or of something else that consists of rows. All are in bytes. */
struct radeon_rows {
    uint64_t target, source;         /* where the first row is */
    uint32_t target_row, source_row; /* how far it is to the next one */
    uint32_t size, count;            /* of each row, and how many there are */
};

/* The same for some of these. */
bool radeon_copy_rows(struct radeon *card, const struct radeon_rows *parts, unsigned count);

/* Have the card finish everything so far, and then use the results, also as textures. This needs
 * RADEON_FLUSH_WORDS. */
void radeon_emit_flush(struct radeon *card);
#define RADEON_FLUSH_WORDS 32

/* --- shaders.c ------------------------------------------------------------- */

/* Put all programs into the memory of the card. */
const char *radeon_load_shaders(struct radeon *card);

/* How many registers a program for pixels or vertices needs at most. */
#define RADEON_SHADER_REGISTERS 4

/* The same for the one that softens corners. */
#define RADEON_SMOOTH_REGISTERS 11

/* What such programs find where. */
enum radeon_constant {
    RADEON_TEXTURE_CONSTANT,
    RADEON_FOG_COLOUR,
    RADEON_CONSTANTS,
};

/* The constants of the one that softens corners, as the bits of floating point numbers. */
extern const uint32_t radeon_smooth_constants[3][4];

uint64_t radeon_vertex_shader(const struct radeon *card);
uint64_t radeon_pixel_shader(const struct radeon *card, const struct gpu_draw *draw);
uint64_t radeon_smooth_shader(const struct radeon *card);

/* --- draw.c ---------------------------------------------------------------- */

extern const struct gpu_operations radeon_operations;

/* Set all registers for drawing that always stay the same. */
const char *radeon_start_drawing(struct radeon *card);

/* --- For the shared buffers ------------------------------------------------ */

#define RADEON_RING_SIZE     (1u << 20)
#define RADEON_STAGING_SIZE  (2u << 20)
#define RADEON_VERTICES_SIZE (GPU_MAX_VERTICES * (uint32_t)sizeof(struct gpu_vertex))
