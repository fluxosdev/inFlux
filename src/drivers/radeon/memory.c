#include <stddef.h>

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/paging.h"
#include "drivers/radeon/radeon.h"
#include "drivers/radeon/registers.h"
#include "drivers/screen.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/memory.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

/*
 * The card has a range of addresses for its own memory, which the firmware has chosen. We add a
 * second one for page frames of the computer, with a table in the memory of the card that tells
 * which these are.
 */

#define MIB (1ul << 20)
#define GIB (1ul << 30)

/* The firmware may use the start and the end of the memory for its own purposes, like for text. */
#define RESERVED (16 * MIB)

/* What is left has to be large enough to be of any use. */
#define MIN_MEMORY (32 * MIB)

#define SHARED_SIZE  (16 * MIB)
#define SHARED_PAGES (SHARED_SIZE / PAGE_SIZE)
#define TABLE_SIZE   (SHARED_PAGES * sizeof(uint64_t))

/* An entry of the table: a physical address and these. */
#define ENTRY_VALID     (1u << 0)
#define ENTRY_SYSTEM    (1u << 1) /* in the memory of the computer */
#define ENTRY_SNOOPED   (1u << 2) /* the caches of the processor are respected */
#define ENTRY_READABLE  (1u << 5)
#define ENTRY_WRITEABLE (1u << 6)

#define ANSWER_TIMEOUT 100 /* milliseconds */

struct radeon_area {
    uint64_t start, end;
    struct radeon_area *next;
};

/* --- The layout ------------------------------------------------------------ */

static uint64_t larger(uint64_t a, uint64_t b)
{
    return a > b ? a : b;
}

static uint64_t smaller(uint64_t a, uint64_t b)
{
    return a < b ? a : b;
}

static uint64_t length(uint64_t start, uint64_t end)
{
    return end > start ? end - start : 0;
}

const char *radeon_look_at_memory(struct radeon *card)
{
    uint32_t size = radeon_read(card, CONFIG_MEMSIZE);
    if (size == 0 || size == UINT32_MAX)
        return "the firmware has not started it";
    uint32_t location = radeon_read(card, MC_VM_FB_LOCATION);
    uint64_t start = (uint64_t)(location & 0xFFFF) << 24;
    uint64_t end = ((uint64_t)(location >> 16) + 1) << 24;
    if (end <= start)
        return "the firmware has not set up its memory";
    card->memory_start = start;
    card->memory_size = end - start < size ? end - start : size;

    /* Leave out the picture, and use what is before or after it, whatever is larger. */
    uint64_t picture_address, picture_size, first = RESERVED;
    uint64_t last = card->memory_size > RESERVED ? card->memory_size - RESERVED : 0;
    screen_find_memory(&picture_address, &picture_size);
    if (picture_size > 0 && picture_address >= card->window_address &&
        picture_address < card->window_address + card->window_size) {
        uint64_t offset = picture_address - card->window_address;
        uint64_t end_before = smaller(last, align_down(offset, MIB));
        uint64_t start_after = larger(first, align_up(offset + picture_size, MIB));
        if (length(first, end_before) >= length(start_after, last))
            last = end_before;
        else
            first = start_after;
    }
    /* The table has to be where the processor can access it. */
    if (first + MIN_MEMORY > last || first + TABLE_SIZE > card->window_size)
        return "there is too little free memory on it";
    card->own_start = start + first;
    card->own_end = start + last;

    /* The page frames follow, if possible. */
    if (start + card->memory_size + SHARED_SIZE <= 4 * GIB && end + SHARED_SIZE <= 4 * GIB)
        card->shared_start = end;
    else if (start >= SHARED_SIZE)
        card->shared_start = (start < 4 * GIB ? start : 4 * GIB) - SHARED_SIZE;
    else
        return "there are no free addresses on it";
    return NULL;
}

uint64_t radeon_find_picture(const struct radeon *card, const struct screen_picture *picture)
{
    uint64_t size = picture->pitch * picture->height, offset = picture->address - card->window_address;
    if (picture->address < card->window_address || offset > card->memory_size ||
        size > card->memory_size - offset || offset + size > card->window_size)
        return 0;
    return card->memory_start + offset;
}

/* --- Shared buffers -------------------------------------------------------- */

static bool allocate_buffer(struct radeon_buffer *buffer, uint32_t size)
{
    if (!buffer->data) {
        void *memory = kmalloc(size + PAGE_SIZE); /* never freed */
        if (!memory)
            return false;
        buffer->data = (void *)align_up((uint64_t)memory, PAGE_SIZE);
        buffer->size = size;
    }
    memset(buffer->data, 0, buffer->size);
    return true;
}

static uint64_t make_entry(uint64_t frame)
{
    return frame | ENTRY_VALID | ENTRY_SYSTEM | ENTRY_SNOOPED | ENTRY_READABLE | ENTRY_WRITEABLE;
}

/* Have a buffer appear at the next free page. */
static void share_buffer(struct radeon *card, struct radeon_buffer *buffer, uint64_t *page)
{
    buffer->address = card->shared_start + *page * PAGE_SIZE;
    for (uint32_t offset = 0; offset < buffer->size; offset += PAGE_SIZE) {
        uint64_t frame = 0;
        paging_translate(kernel_space.root, (uint64_t)buffer->data + offset, &frame, NULL);
        card->shared_table[(*page)++] = make_entry(frame);
    }
}

static bool allocate_buffers(struct radeon *card)
{
    if (!card->unused_frame)
        card->unused_frame = pmm_alloc();
    if (!card->shared_table)
        card->shared_table = vmm_map_device(
            card->window_address + card->own_start - card->memory_start, TABLE_SIZE);
    return card->unused_frame && card->shared_table &&
           allocate_buffer(&card->ring, RADEON_RING_SIZE) &&
           allocate_buffer(&card->fence, PAGE_SIZE) &&
           allocate_buffer(&card->staging, RADEON_STAGING_SIZE) &&
           allocate_buffer(&card->vertices[0], RADEON_VERTICES_SIZE) &&
           allocate_buffer(&card->vertices[1], RADEON_VERTICES_SIZE);
}

_Static_assert(RADEON_RING_SIZE + PAGE_SIZE + RADEON_STAGING_SIZE + 2 * RADEON_VERTICES_SIZE <=
                   SHARED_SIZE, "all of them have to fit");

static void fill_table(struct radeon *card)
{
    uint64_t page = 0;
    share_buffer(card, &card->ring, &page);
    share_buffer(card, &card->fence, &page);
    share_buffer(card, &card->staging, &page);
    share_buffer(card, &card->vertices[0], &page);
    share_buffer(card, &card->vertices[1], &page);
    while (page < SHARED_PAGES)
        card->shared_table[page++] = make_entry(card->unused_frame);
}

/* --- Starting -------------------------------------------------------------- */

/* Tell the card where its memory is, which are mostly the values that it has already. */
static void set_up_ranges(struct radeon *card)
{
    uint64_t end = card->memory_start + card->memory_size - 1;
    for (uint32_t i = 0; i < 32 * 0x18; i += 0x18) {
        for (uint32_t j = 0; j < 5 * 4; j += 4)
            radeon_write(card, HDP_SURFACES + i + j, 0);
    }
    radeon_read(card, HDP_DEBUG1);
    radeon_write(card, MC_VM_SYSTEM_APERTURE_LOW_ADDR, (uint32_t)(card->memory_start >> 12));
    radeon_write(card, MC_VM_SYSTEM_APERTURE_HIGH_ADDR, (uint32_t)(end >> 12));
    /* The second page after the start is ours, but nothing important, see below. */
    radeon_write(card, MC_VM_SYSTEM_APERTURE_DEFAULT_ADDR,
                 (uint32_t)((card->own_start + TABLE_SIZE) >> 12));
    radeon_write(card, HDP_NONSURFACE_BASE, (uint32_t)(card->memory_start >> 8));
    radeon_write(card, HDP_NONSURFACE_INFO, 2 << 7);
    radeon_write(card, HDP_NONSURFACE_SIZE, 0x3FFFFFFF);
    radeon_write(card, MC_VM_AGP_BASE, 0);
    radeon_write(card, MC_VM_AGP_TOP, 0x0FFFFFFF);
    radeon_write(card, MC_VM_AGP_BOT, 0x0FFFFFFF);
}

/* Everything outside of the memory of the card is looked up in the table. */
static void set_up_translation(struct radeon *card)
{
    radeon_write(card, VM_L2_CNTL, ENABLE_L2_CACHE | ENABLE_L2_FRAGMENT_PROCESSING |
                                   ENABLE_L2_PTE_CACHE_LRU_UPDATE_BY_WRITE |
                                   EFFECTIVE_L2_QUEUE_SIZE(7));
    radeon_write(card, VM_L2_CNTL2, 0);
    radeon_write(card, VM_L2_CNTL3, CACHE_UPDATE_MODE(2));
    uint32_t control = ENABLE_L1_TLB | ENABLE_L1_FRAGMENT_PROCESSING |
                       SYSTEM_ACCESS_MODE_NOT_IN_SYS | EFFECTIVE_L1_TLB_SIZE(5) |
                       EFFECTIVE_L1_QUEUE_SIZE(5);
    for (uint32_t i = 0; i < 3; i++)
        radeon_write(card, MC_VM_MD_L1_TLB0_CNTL + i * 4, control);
    for (uint32_t i = 0; i < 4; i++)
        radeon_write(card, MC_VM_MB_L1_TLB0_CNTL + i * 4, control);

    uint64_t end = card->shared_start + SHARED_SIZE - 1;
    radeon_write(card, VM_CONTEXT0_PAGE_TABLE_START_ADDR, (uint32_t)(card->shared_start >> 12));
    radeon_write(card, VM_CONTEXT0_PAGE_TABLE_END_ADDR, (uint32_t)(end >> 12));
    radeon_write(card, VM_CONTEXT0_PAGE_TABLE_BASE_ADDR, (uint32_t)(card->own_start >> 12));
    radeon_write(card, VM_CONTEXT0_PROTECTION_FAULT_DEFAULT_ADDR,
                 (uint32_t)(card->unused_frame >> 12));
    radeon_write(card, VM_CONTEXT0_CNTL, ENABLE_CONTEXT | RANGE_PROTECTION_FAULT_ENABLE_DEFAULT);
    for (uint32_t i = 1; i < VM_CONTEXTS; i++)
        radeon_write(card, VM_CONTEXT0_CNTL + i * 4, 0);
}

/* Have the card read the table anew. */
static bool forget_translations(struct radeon *card)
{
    /* This gets what we have written on its way. The usual register for that does not work. */
    radeon_write(card, HDP_DEBUG1, 0);
    (void)card->shared_table[0];

    uint64_t end = card->shared_start + SHARED_SIZE - 1;
    radeon_write(card, VM_CONTEXT0_INVALIDATION_LOW_ADDR, (uint32_t)(card->shared_start >> 12));
    radeon_write(card, VM_CONTEXT0_INVALIDATION_HIGH_ADDR, (uint32_t)(end >> 12));
    radeon_write(card, VM_CONTEXT0_REQUEST_RESPONSE, REQUEST_INVALIDATE);
    for (int i = 0; i < ANSWER_TIMEOUT; i++) {
        uint32_t response = RESPONSE(radeon_read(card, VM_CONTEXT0_REQUEST_RESPONSE));
        if (response != 0)
            return response != RESPONSE_FAILED;
        radeon_pause(1);
    }
    return false;
}

static void free_all(struct radeon *card)
{
    while (card->areas) {
        struct radeon_area *next = card->areas->next;
        kfree(card->areas);
        card->areas = next;
    }
}

const char *radeon_start_memory(struct radeon *card)
{
    free_all(card);
    if (!allocate_buffers(card))
        return "memory is exhausted";
    set_up_ranges(card);
    fill_table(card);
    set_up_translation(card);
    if (!forget_translations(card))
        return "it does not accept the table of page frames";
    /* The table comes first, and a page for what goes to a wrong address. */
    if (radeon_allocate(card, TABLE_SIZE + PAGE_SIZE) != card->own_start)
        return "memory is exhausted";
    return NULL;
}

/* --- The memory of the card ------------------------------------------------ */

uint64_t radeon_allocate(struct radeon *card, uint64_t size)
{
    size = align_up(size, PAGE_SIZE);
    uint64_t start = card->own_start;
    struct radeon_area **link = &card->areas;
    while (*link && (*link)->start - start < size) {
        start = (*link)->end;
        link = &(*link)->next;
    }
    if (!*link && card->own_end - start < size)
        return 0;
    struct radeon_area *area = kmalloc(sizeof(*area));
    if (!area)
        return 0;
    *area = (struct radeon_area){ start, start + size, *link };
    *link = area;
    return start;
}

void radeon_free(struct radeon *card, uint64_t address)
{
    if (!address)
        return;
    radeon_wait(card, card->last_number);
    for (struct radeon_area **link = &card->areas; *link; link = &(*link)->next) {
        struct radeon_area *area = *link;
        if (area->start == address) {
            *link = area->next;
            kfree(area);
            return;
        }
    }
}
