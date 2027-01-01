#include "drivers/sound.h"

#include <stddef.h>

#include "abi/errno.h"
#include "abi/syscall.h"
#include "arch/x86_64/cpu.h"
#include "arch/x86_64/timer.h"
#include "fs/vfs.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/memory.h"
#include "proc/mutex.h"
#include "proc/spinlock.h"
#include "proc/thread.h"

/*
 * The card goes through the pieces on its own, and a thread looks regularly how far it is. That is
 * exact enough, as there is always something in store, and it works as well on computers whose
 * firmware has not set up an interrupt for the card.
 *
 * Positions are counted in bytes since the start, and wrap when they are used. What lies between
 * `cleared` and `written` is still to be played, or just being played. All the rest is silence, so
 * nothing is heard twice if a program is too slow.
 *
 * The volume is not that of the card, because not every card has one, and they differ a lot. What
 * programs write is kept as it is, and the card gets a copy with the volume applied. This way, a
 * change can be heard at once, and not only after what is already in store.
 */

#define RING_SIZE (SOUND_PIECES * PAGE_SIZE)

_Static_assert(RING_SIZE > MAX_TRANSFER, "a write has to fit, as playing only starts after it");

/* The card may have fetched this much in advance, so what is written there would not be heard. */
#define MARGIN PAGE_SIZE

/* In milliseconds. */
#define UPDATE_INTERVAL 10
#define LOOK_INTERVAL   500
#define STALL_TIMEOUT   2000 /* the card is broken if it does not go on for that long */
#define TAIL            100  /* of silence, for what is on the way after it has left the memory */

static struct sound_card *card;
static struct mutex card_mutex; /* held while the driver does something that takes time */

static struct spinlock lock; /* protects everything below */
static bool in_use;
static bool is_playing;
static uint64_t played, cleared, written; /* the second one is always the start of a piece */
static uint64_t tail;                     /* in bytes */
static uint64_t stall_tick;               /* when the card counts as broken if it does not go on */
static struct wait_queue started, moved;
static int16_t *samples; /* what programs have written, at the same places as in the pieces */
static struct sound_settings settings = { .volume = SOUND_USUAL_VOLUME };

/* --- The volume ------------------------------------------------------------ */

#define FACTOR_BITS 16
#define FACTOR_ONE  (1 << FACTOR_BITS) /* leaves the samples as they are */

/* What to multiply the samples with. */
static int get_factor(void)
{
    if (settings.is_muted || settings.volume == 0)
        return 0;
    uint64_t factor = (uint64_t)FACTOR_ONE << 16;
    /* A quarter of a decibel less is 0.97163 times as much. */
    for (int i = 0; i < (SOUND_MAX_VOLUME - settings.volume) * 8 / 5; i++)
        factor = factor * 63677 >> 16;
    return (int)(factor >> 16);
}

/* --- Progress -------------------------------------------------------------- */

static uint8_t *piece_at(uint64_t position)
{
    return phys_to_virt(card->pieces[position / PAGE_SIZE % SOUND_PIECES]);
}

static void clear_piece(uint64_t position)
{
    memset(samples + position % RING_SIZE / sizeof(samples[0]), 0, PAGE_SIZE);
    memset(piece_at(position), 0, PAGE_SIZE);
    cache_flush(piece_at(position), PAGE_SIZE);
}

/* Give the card what has been written between two positions. If the second half of the last sample
 * is still missing, that one has to wait. Needs the lock. */
static void pass_on(uint64_t start, uint64_t end)
{
    int factor = get_factor();
    start = align_down(start, sizeof(samples[0]));
    end = align_down(end, sizeof(samples[0]));
    while (start < end) {
        size_t offset = start % PAGE_SIZE, size = PAGE_SIZE - offset;
        if (size > end - start)
            size = end - start;
        const int16_t *source = samples + start % RING_SIZE / sizeof(samples[0]);
        int16_t *target = (int16_t *)(piece_at(start) + offset);
        for (size_t i = 0; i < size / sizeof(samples[0]); i++)
            target[i] = (int16_t)((source[i] * factor + FACTOR_ONE / 2) >> FACTOR_BITS);
        cache_flush(target, size);
        start += size;
    }
}

/* Look how far the card is. Needs the lock, and that it is playing. */
static void update(void)
{
    uint64_t step = (card->operations->position(card) + RING_SIZE - played % RING_SIZE) % RING_SIZE;
    if (step > 0 && step <= RING_SIZE - PAGE_SIZE) { /* otherwise it has gone back a little */
        played += step;
        stall_tick = timer_ticks_after(STALL_TIMEOUT);
    }
    for (; cleared + PAGE_SIZE <= played; cleared += PAGE_SIZE)
        clear_piece(cleared);
}

static bool has_stalled(void)
{
    return is_playing && timer_ticks() >= stall_tick;
}

static void watch(void *unused)
{
    (void)unused;
    uint64_t next_look = 0;
    for (;;) {
        uint64_t flags = spin_lock(&lock);
        while (!is_playing)
            wait_queue_sleep(&started, &lock);
        update();
        wait_queue_wake_all(&moved);
        spin_unlock(&lock, flags);
        if (timer_ticks() >= next_look) {
            mutex_lock(&card_mutex);
            card->operations->look(card);
            mutex_unlock(&card_mutex);
            next_look = timer_ticks_after(LOOK_INTERVAL);
        }
        thread_pause(UPDATE_INTERVAL);
    }
}

/* --- The file -------------------------------------------------------------- */

static int64_t sound_write(struct inode *inode, const void *buffer, size_t count, uint64_t *offset,
                           bool append)
{
    (void)inode, (void)offset, (void)append;
    size_t done = 0;
    int error = 0;
    uint64_t flags = spin_lock(&lock);
    while (done < count && !error) {
        if (is_playing) {
            update();
            /* If the program was too slow, go on where it can still be heard. */
            if (written < played + MARGIN)
                written += align_up(played + MARGIN - written, SOUND_FRAME_SIZE);
        }
        size_t space = cleared + RING_SIZE - written;
        if (space == 0) {
            if (has_stalled())
                error = -EIO;
            else if (!wait_queue_sleep_interruptible(&moved, &lock))
                error = -EINTR;
            continue;
        }
        size_t start = written % RING_SIZE, chunk = RING_SIZE - start;
        if (chunk > space)
            chunk = space;
        if (chunk > count - done)
            chunk = count - done;
        memcpy((uint8_t *)samples + start, (const uint8_t *)buffer + done, chunk);
        pass_on(written, written + chunk);
        written += chunk;
        done += chunk;
    }
    if (done > 0 && !is_playing) {
        card->operations->start(card);
        is_playing = true;
        stall_tick = timer_ticks_after(STALL_TIMEOUT);
        wait_queue_wake_all(&started);
    }
    spin_unlock(&lock, flags);
    return done > 0 ? (int64_t)done : error; /* the next attempt gets the error */
}

/* Wait until everything has been played, and stop. */
static void sound_release(struct inode *inode)
{
    (void)inode;
    uint64_t flags = spin_lock(&lock);
    while (is_playing && played < written + tail && !has_stalled()) {
        if (!wait_queue_sleep_interruptible(&moved, &lock))
            break;
    }
    bool stalled = has_stalled();
    is_playing = false;
    spin_unlock(&lock, flags);
    if (stalled)
        kprintf("sound: the card did not go on playing\n");

    mutex_lock(&card_mutex);
    card->operations->stop(card);
    mutex_unlock(&card_mutex);
    __atomic_store_n(&in_use, false, __ATOMIC_RELEASE);
}

static const struct inode_operations operations = {
    .write = sound_write,
    .release = sound_release,
};

int sound_open(unsigned rate, struct file **result)
{
    static struct inode sound;
    if (!card)
        return -ENODEV;
    if (__atomic_exchange_n(&in_use, true, __ATOMIC_ACQUIRE))
        return -EBUSY;

    mutex_lock(&card_mutex);
    int error = card->operations->prepare(card, rate);
    mutex_unlock(&card_mutex);
    if (error) {
        __atomic_store_n(&in_use, false, __ATOMIC_RELEASE);
        return error;
    }
    for (uint64_t position = 0; position < RING_SIZE; position += PAGE_SIZE)
        clear_piece(position);
    played = cleared = written = 0;
    tail = (uint64_t)rate * SOUND_FRAME_SIZE * TAIL / 1000;
    sound = (struct inode){ &operations, INODE_DEVICE, 1 };
    return vfs_open_inode(&sound, O_WRONLY, result); /* if this fails, it releases it */
}

/* --- Settings -------------------------------------------------------------- */

int sound_get_info(struct sound_info *info)
{
    if (!card)
        return -ENODEV;
    memset(info, 0, sizeof(*info));
    mutex_lock(&card_mutex);
    card->operations->describe(card, info);
    mutex_unlock(&card_mutex);
    uint64_t flags = spin_lock(&lock);
    info->settings = settings;
    spin_unlock(&lock, flags);
    return 0;
}

int sound_configure(const struct sound_settings *new_settings)
{
    if (!card)
        return -ENODEV;
    if (new_settings->volume < 0 || new_settings->volume > SOUND_MAX_VOLUME)
        return -EINVAL;
    uint64_t flags = spin_lock(&lock);
    settings.volume = new_settings->volume;
    settings.is_muted = new_settings->is_muted != 0;
    if (is_playing) {
        update();
        pass_on(played, written);
    }
    spin_unlock(&lock, flags);
    return 0;
}

/* --------------------------------------------------------------------------- */

bool sound_register(struct sound_card *new_card)
{
    if (card)
        return false;
    samples = kmalloc(RING_SIZE);
    if (!samples || !thread_create("sound", watch, NULL)) {
        kfree(samples);
        return false;
    }
    card = new_card;
    return true;
}
