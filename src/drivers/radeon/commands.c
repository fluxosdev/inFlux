#include <stddef.h>

#include "abi/files.h"
#include "arch/x86_64/timer.h"
#include "drivers/radeon/radeon.h"
#include "drivers/radeon/registers.h"
#include "fs/vfs.h"
#include "lib/kprintf.h"
#include "mm/heap.h"
#include "proc/thread.h"

/*
 * The card reads its commands from a ring in the memory of the computer. Two small processors do
 * that, and their programs have to be loaded first: one fetches commands ahead of time, and the
 * other carries them out.
 *
 * Every time something is submitted it gets a number, which the card writes into memory once all of
 * it is done. We look there now and then instead of having it send an interrupt: most waiting
 * is over before another thread could have done anything.
 */

#define RING_WORDS    (RADEON_RING_SIZE / 4)
#define ALIGNMENT     16   /* words, in which the card gets them */
#define SUBMIT_WORDS  32   /* what radeon_submit() adds at most */
#define HANG_TIMEOUT  5000 /* milliseconds without any progress */
#define RESET_TIME    15
#define SHORT_TIMEOUT 200 /* for something simple */

#define FIRMWARE "/usr/share/firmware/radeon/"
#define FETCHER_WORDS  848
#define EXECUTOR_WORDS 1360

/* --- Commands -------------------------------------------------------------- */

static void add(struct radeon *card, uint32_t word)
{
    ((uint32_t *)card->ring.data)[card->write_index] = word;
    card->write_index = (card->write_index + 1) % RING_WORDS;
}

void radeon_emit(struct radeon *card, unsigned packet, const uint32_t *words, unsigned count)
{
    add(card, 3u << 30 | (count - 1) << 16 | packet << 8);
    for (unsigned i = 0; i < count; i++)
        add(card, words[i]);
}

/* Every kind of registers has a command of its own. */
static const struct {
    uint32_t start, end;
    unsigned packet;
} register_kinds[] = {
    { 0x08000, 0x0AC00, PACKET_SET_CONFIG_REG },
    { 0x28000, 0x29000, PACKET_SET_CONTEXT_REG },
    { 0x30000, 0x32000, PACKET_SET_ALU_CONST },
    { 0x38000, 0x3C000, PACKET_SET_RESOURCE },
    { 0x3C000, 0x3CFF0, PACKET_SET_SAMPLER },
    { 0x3CFF0, 0x3E200, PACKET_SET_CTL_CONST },
};

void radeon_emit_registers(struct radeon *card, uint32_t first, const uint32_t *values,
                           unsigned count)
{
    unsigned kind = 0;
    while (first >= register_kinds[kind].end)
        kind++;
    add(card, 3u << 30 | count << 16 | register_kinds[kind].packet << 8);
    add(card, (first - register_kinds[kind].start) / 4);
    for (unsigned i = 0; i < count; i++)
        add(card, values[i]);
}

/* Tell the card how far it can go. */
static void pass_on(struct radeon *card)
{
    while (card->write_index % ALIGNMENT != 0)
        add(card, PACKET2);
    memory_barrier();
    radeon_write(card, CP_RB_WPTR, card->write_index);
    radeon_read(card, CP_RB_WPTR); /* so that it does not take its time to get there */
}

/* --- Waiting --------------------------------------------------------------- */

static uint32_t finished_number(const struct radeon *card)
{
    return *(const volatile uint32_t *)card->fence.data;
}

/* Something to wait for, as long as the card gets on. */
struct progress {
    uint64_t start, end; /* ticks */
    uint32_t read_index, number;
};

static struct progress start_waiting(void)
{
    return (struct progress){ timer_ticks(), timer_ticks_after(HANG_TIMEOUT), 0, 0 };
}

/* Wait a little. Returns false if there has been no progress for too long. */
static bool keep_waiting(struct radeon *card, struct progress *progress)
{
    if (timer_ticks() == progress->start) { /* it often takes less than that */
        cpu_relax();
        return true;
    }
    uint32_t read_index = radeon_read(card, CP_RB_RPTR), number = finished_number(card);
    if (read_index != progress->read_index || number != progress->number) {
        progress->read_index = read_index;
        progress->number = number;
        progress->end = timer_ticks_after(HANG_TIMEOUT);
    } else if (timer_ticks() >= progress->end) {
        return false;
    }
    thread_pause(1);
    return true;
}

bool radeon_wait(struct radeon *card, uint32_t number)
{
    struct progress progress = start_waiting();
    while (card->state == RADEON_RUNNING && (int32_t)(finished_number(card) - number) < 0) {
        if (!keep_waiting(card, &progress))
            radeon_give_up(card, "it does not finish what it is drawing");
    }
    memory_barrier();
    return card->state == RADEON_RUNNING;
}

bool radeon_is_busy(const struct radeon *card)
{
    return card->state == RADEON_RUNNING &&
           finished_number(card) != __atomic_load_n(&card->last_number, __ATOMIC_RELAXED);
}

static uint32_t free_words(const struct radeon *card)
{
    return (radeon_read(card, CP_RB_RPTR) - card->write_index - 1) % RING_WORDS;
}

bool radeon_reserve(struct radeon *card, unsigned count)
{
    count += SUBMIT_WORDS;
    if (card->state != RADEON_RUNNING)
        return false;
    if (free_words(card) >= count)
        return true;
    pass_on(card);
    struct progress progress = start_waiting();
    while (free_words(card) < count) {
        if (!keep_waiting(card, &progress)) {
            radeon_give_up(card, "it does not take more commands");
            return false;
        }
    }
    return true;
}

uint32_t radeon_submit(struct radeon *card)
{
    if (card->state != RADEON_RUNNING)
        return 0;
    if (++card->last_number == 0) /* this means that something went wrong */
        card->last_number = 1;
    RADEON_EMIT(card, PACKET_SURFACE_SYNC,
                TC_ACTION_ENA | VC_ACTION_ENA | SH_ACTION_ENA | FULL_CACHE_ENA, UINT32_MAX, 0, 10);
    RADEON_EMIT(card, PACKET_EVENT_WRITE_EOP, EVENT_TYPE(CACHE_FLUSH_AND_INV_TS) | EVENT_INDEX(5),
                (uint32_t)card->fence.address,
                (uint32_t)(card->fence.address >> 32) | DATA_SEL_32_BITS, card->last_number, 0);
    pass_on(card);
    return card->last_number;
}

/* --- Copying --------------------------------------------------------------- */

#define MAX_COPY   0x1FFF00u /* bytes at once */
#define COPY_WORDS 6         /* for that */
#define END_WORDS  8         /* after the last one */
#define ROW_BATCH  64        /* rows to make room for at once, as asking the card takes time */

/* The programs of the card must not see what was in memory before. */
static void emit_invalidation(struct radeon *card)
{
    RADEON_EMIT(card, PACKET_SURFACE_SYNC,
                TC_ACTION_ENA | VC_ACTION_ENA | SH_ACTION_ENA | FULL_CACHE_ENA, UINT32_MAX, 0, 10);
}

void radeon_emit_flush(struct radeon *card)
{
    /* What has been drawn must have left the caches. */
    RADEON_EMIT(card, PACKET_EVENT_WRITE, EVENT_TYPE(FLUSH_AND_INV_CB_META) | EVENT_INDEX(0));
    RADEON_EMIT(card, PACKET_EVENT_WRITE, EVENT_TYPE(FLUSH_AND_INV_DB_META) | EVENT_INDEX(0));
    RADEON_EMIT(card, PACKET_EVENT_WRITE, EVENT_TYPE(CACHE_FLUSH_AND_INV) | EVENT_INDEX(0));
    RADEON_SET(card, WAIT_UNTIL, WAIT_3D_IDLE | WAIT_3D_IDLECLEAN);
    emit_invalidation(card);
}

/* Copy one piece of memory. The last one of several has to be marked. */
static void emit_copy(struct radeon *card, uint64_t target, uint64_t source, uint32_t size,
                      bool is_last)
{
    while (size > 0) {
        uint32_t chunk = size < MAX_COPY ? size : MAX_COPY;
        size -= chunk;
        RADEON_EMIT(card, PACKET_CP_DMA, (uint32_t)source,
                    (uint32_t)(source >> 32) | (size == 0 && is_last ? CP_SYNC : 0),
                    (uint32_t)target, (uint32_t)(target >> 32), chunk);
        source += chunk;
        target += chunk;
    }
}

static void emit_end_of_copy(struct radeon *card)
{
    RADEON_SET(card, WAIT_UNTIL, WAIT_CP_DMA_IDLE);
    emit_invalidation(card);
}

bool radeon_copy(struct radeon *card, uint64_t target, uint64_t source, uint32_t size)
{
    if (!radeon_reserve(card, RADEON_FLUSH_WORDS + COPY_WORDS * (size / MAX_COPY + 1) + END_WORDS))
        return false;
    radeon_emit_flush(card);
    emit_copy(card, target, source, size, true);
    emit_end_of_copy(card);
    return true;
}

bool radeon_copy_rows(struct radeon *card, const struct radeon_rows *parts, unsigned count)
{
    if (!radeon_reserve(card, RADEON_FLUSH_WORDS))
        return false;
    radeon_emit_flush(card);
    for (unsigned i = 0; i < count; i++) {
        struct radeon_rows part = parts[i];
        if (part.size == part.target_row && part.size == part.source_row &&
            part.count <= UINT32_MAX / part.size) { /* there is nothing between them */
            part.size *= part.count;
            part.count = 1;
        }
        for (uint32_t row = 0; row < part.count; row++) {
            uint32_t rows = part.count < ROW_BATCH ? part.count : ROW_BATCH;
            if (row % ROW_BATCH == 0 &&
                !radeon_reserve(card, rows * COPY_WORDS * (part.size / MAX_COPY + 1) + END_WORDS))
                return false;
            emit_copy(card, part.target + (uint64_t)row * part.target_row,
                      part.source + (uint64_t)row * part.source_row, part.size,
                      i + 1 == count && row + 1 == part.count);
        }
    }
    emit_end_of_copy(card);
    return true;
}

/* --- Starting -------------------------------------------------------------- */

/* The files have the most significant byte of each word first. */
static uint32_t *read_microcode(const char *path, uint32_t words)
{
    struct file *file;
    if (vfs_open(path, O_RDONLY, &file) != 0)
        return NULL;
    uint32_t *code = kmalloc(words * sizeof(uint32_t) + 1);
    size_t size = 0;
    int64_t count = 1;
    while (code && count > 0 && size <= words * sizeof(uint32_t)) {
        count = vfs_read(file, (uint8_t *)code + size, words * sizeof(uint32_t) + 1 - size);
        if (count > 0)
            size += (size_t)count;
    }
    vfs_close(file);
    if (!code || count < 0 || size != words * sizeof(uint32_t)) {
        kfree(code);
        return NULL;
    }
    for (uint32_t i = 0; i < words; i++)
        code[i] = __builtin_bswap32(code[i]);
    return code;
}

static void reset_processors(struct radeon *card)
{
    radeon_write(card, GRBM_SOFT_RESET, RESET_CP);
    radeon_read(card, GRBM_SOFT_RESET);
    radeon_pause(RESET_TIME);
    radeon_write(card, GRBM_SOFT_RESET, 0);
}

static bool load_microcode(struct radeon *card)
{
    uint32_t *fetcher = read_microcode(FIRMWARE "RV770_pfp.bin", FETCHER_WORDS);
    uint32_t *executor = read_microcode(FIRMWARE "RV770_me.bin", EXECUTOR_WORDS);
    if (fetcher && executor) {
        radeon_write(card, CP_ME_CNTL, CP_ME_HALT | CP_PFP_HALT);
        radeon_write(card, SCRATCH_UMSK, 0);
        radeon_write(card, CP_RB_CNTL, RB_NO_UPDATE | RB_BLKSZ(15) | RB_BUFSZ(3));
        reset_processors(card);
        radeon_write(card, CP_PFP_UCODE_ADDR, 0);
        for (uint32_t i = 0; i < FETCHER_WORDS; i++)
            radeon_write(card, CP_PFP_UCODE_DATA, fetcher[i]);
        radeon_write(card, CP_ME_RAM_WADDR, 0);
        for (uint32_t i = 0; i < EXECUTOR_WORDS; i++)
            radeon_write(card, CP_ME_RAM_DATA, executor[i]);
        radeon_write(card, CP_PFP_UCODE_ADDR, 0);
        radeon_write(card, CP_ME_RAM_WADDR, 0);
        radeon_write(card, CP_ME_RAM_RADDR, 0);
    }
    bool loaded = fetcher && executor;
    kfree(fetcher);
    kfree(executor);
    return loaded;
}

static void start_ring(struct radeon *card)
{
    reset_processors(card);
    /* Both sizes are counted in 8 bytes, and are powers of two. */
    uint32_t control = RB_BLKSZ((uint32_t)__builtin_ctz(4096 / 8)) |
                       RB_BUFSZ((uint32_t)__builtin_ctz(RADEON_RING_SIZE / 8)) | RB_NO_UPDATE;
    radeon_write(card, CP_RB_CNTL, control);
    radeon_write(card, CP_SEM_WAIT_TIMER, 0);
    radeon_write(card, CP_RB_WPTR_DELAY, 0);
    radeon_write(card, CP_RB_CNTL, control | RB_RPTR_WR_ENA);
    radeon_write(card, CP_RB_RPTR_WR, 0);
    radeon_write(card, CP_RB_WPTR, 0);
    radeon_pause(1);
    radeon_write(card, CP_RB_CNTL, control);
    radeon_write(card, CP_RB_BASE, (uint32_t)(card->ring.address >> 8));
    radeon_write(card, CP_DEBUG, 1u << 27 | 1u << 28);
    card->write_index = 0;
}

/* See whether a command does what it should. */
static bool test_ring(struct radeon *card)
{
    radeon_write(card, SCRATCH_REG0, 0xCAFEDEAD);
    RADEON_SET(card, SCRATCH_REG0, 0xDEADBEEF);
    pass_on(card);
    for (int i = 0; i < SHORT_TIMEOUT; i++) {
        if (radeon_read(card, SCRATCH_REG0) == 0xDEADBEEF)
            return true;
        radeon_pause(1);
    }
    return false;
}

const char *radeon_start_commands(struct radeon *card)
{
    if (!load_microcode(card))
        return "there is no microcode for it in " FIRMWARE;
    start_ring(card);
    RADEON_EMIT(card, PACKET_ME_INITIALIZE, 1, 0, 7, 1u << 16, 0, 0);
    pass_on(card);
    radeon_write(card, CP_ME_CNTL, 0xFF);
    if (!test_ring(card))
        return "it does not carry out commands";

    /* Now the same with memory, which also shows whether it finds that. */
    card->last_number = 0;
    card->staging_number = 0;
    card->state = RADEON_RUNNING;
    if (!radeon_wait(card, radeon_submit(card)))
        return "it does not write into memory";
    return NULL;
}
