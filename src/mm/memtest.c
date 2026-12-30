#include "mm/memtest.h"

#include <stddef.h>
#include <stdint.h>

#include "kernel/panic.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/memory.h"
#include "mm/pmm.h"
#include "mm/vmm.h"

#define CHECK(condition) \
    do { \
        if (!(condition)) \
            panic("memtest: failed at %s:%d: %s", __FILE__, __LINE__, #condition); \
    } while (0)

/* An otherwise unused part of the kernel's address space. */
#define TEST_BASE (KERNEL_STACKS_BASE + KERNEL_STACKS_SIZE)

#define HEAP_SLOTS      256
#define HEAP_OPERATIONS 50000
#define HEAP_MAX_ALLOC  2048

static uint64_t next_random(void)
{
    static uint64_t state = 0x9E3779B97F4A7C15ull;
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

/* Allocate every free frame and link them into a list stored in the frames
 * themselves. A frame handed out twice, or two frames sharing memory, would
 * overwrite each other's address. */
static void test_pmm(void)
{
    size_t before = pmm_free_frames();
    size_t count = 0;
    uint64_t head = 0;

    for (uint64_t phys; (phys = pmm_alloc()) != 0; count++) {
        CHECK(phys % PAGE_SIZE == 0);
        uint64_t *frame = phys_to_virt(phys);
        frame[0] = head;
        frame[1] = phys;
        head = phys;
    }
    CHECK(count == before);
    CHECK(pmm_free_frames() == 0);

    /* With nothing left, the layers above must fail cleanly. The heap may still hold
     * free blocks of its own, so ask it for more than those can satisfy. */
    CHECK(!vmm_alloc(&kernel_space, TEST_BASE, PAGE_SIZE, PAGE_WRITE));
    CHECK(kmalloc(64 << 20) == NULL);

    while (head) {
        uint64_t *frame = phys_to_virt(head);
        CHECK(frame[1] == head);
        uint64_t next = frame[0];
        pmm_free(head);
        head = next;
        count--;
    }
    CHECK(count == 0);
    CHECK(pmm_free_frames() == before);
    kprintf("memtest: pmm ok, %lu frames\n", before);
}

static void test_vmm(void)
{
    /* Two views of one frame must show the same memory. */
    uint64_t first = TEST_BASE, second = TEST_BASE + LARGE_PAGE_SIZE + PAGE_SIZE;
    uint64_t frame = pmm_alloc(), phys;
    CHECK(frame);
    CHECK(paging_map(kernel_space.root, first, frame, PAGE_SIZE, PAGE_WRITE | PAGE_NOEXEC));
    CHECK(paging_map(kernel_space.root, second, frame, PAGE_SIZE, PAGE_WRITE | PAGE_NOEXEC));
    *(volatile uint64_t *)first = 0x1122334455667788ull;
    CHECK(*(volatile uint64_t *)second == 0x1122334455667788ull);
    CHECK(*(volatile uint64_t *)phys_to_virt(frame) == 0x1122334455667788ull);
    CHECK(paging_translate(kernel_space.root, second + 0x123, &phys, NULL) && phys == frame + 0x123);

    /* Remapping an address must not leave the old translation in the TLB. */
    uint64_t other = pmm_alloc();
    CHECK(other);
    *(volatile uint64_t *)phys_to_virt(other) = 0x99;
    CHECK(paging_unmap(kernel_space.root, first) == frame);
    CHECK(!paging_translate(kernel_space.root, first, &phys, NULL));
    CHECK(paging_map(kernel_space.root, first, other, PAGE_SIZE, PAGE_WRITE | PAGE_NOEXEC));
    CHECK(*(volatile uint64_t *)first == 0x99);
    CHECK(paging_unmap(kernel_space.root, first) == other);
    CHECK(paging_unmap(kernel_space.root, second) == frame);
    pmm_free(other);
    pmm_free(frame);

    /* The direct map, large pages included, must translate to itself. */
    uint64_t probe = (uint64_t)phys_to_virt(frame) + 0x456;
    CHECK(paging_translate(kernel_space.root, probe, &phys, NULL) && phys == frame + 0x456);

    /* Running out of memory half-way must give everything back. The first round
     * leaves page tables behind for the second one to reuse. */
    size_t remaining = 0;
    for (int round = 0; round < 2; round++) {
        uint64_t too_much = (pmm_free_frames() + 1) * PAGE_SIZE;
        CHECK(!vmm_alloc(&kernel_space, TEST_BASE, too_much, PAGE_WRITE | PAGE_NOEXEC));
        CHECK(!paging_translate(kernel_space.root, TEST_BASE, &phys, NULL));
        if (round == 0)
            remaining = pmm_free_frames();
        else
            CHECK(pmm_free_frames() == remaining);
    }
    kprintf("memtest: vmm ok\n");
}

static void test_heap(void)
{
    static struct {
        uint8_t *data;
        size_t size;
        uint8_t fill;
    } slots[HEAP_SLOTS];

    size_t used_before = heap_check();
    for (int i = 0; i < HEAP_OPERATIONS; i++) {
        size_t slot = next_random() % HEAP_SLOTS;
        if (slots[slot].data) {
            for (size_t j = 0; j < slots[slot].size; j++)
                CHECK(slots[slot].data[j] == slots[slot].fill);
            kfree(slots[slot].data);
            slots[slot].data = NULL;
        } else {
            size_t size = next_random() % HEAP_MAX_ALLOC;
            uint8_t *data = kmalloc(size);
            CHECK(data && (uint64_t)data % 16 == 0);
            slots[slot].data = data;
            slots[slot].size = size;
            slots[slot].fill = (uint8_t)next_random();
            memset(data, slots[slot].fill, size);
        }
        if (i % 1000 == 0)
            heap_check();
    }
    for (size_t slot = 0; slot < HEAP_SLOTS; slot++)
        kfree(slots[slot].data);
    CHECK(heap_check() == used_before);

    /* Larger than one growth step, so it has to span freshly mapped pages. */
    size_t large = 3 << 20;
    uint8_t *data = kmalloc(large);
    CHECK(data);
    memset(data, 0x5A, large);
    CHECK(data[0] == 0x5A && data[large - 1] == 0x5A);
    kfree(data);

    CHECK(kmalloc(SIZE_MAX) == NULL);
    CHECK(kmalloc((pmm_free_frames() + 1) * PAGE_SIZE) == NULL);
    CHECK(heap_check() == used_before);
    kprintf("memtest: heap ok, %d operations\n", HEAP_OPERATIONS);
}

size_t memtest_count_frames(void)
{
    return pmm_free_frames() + heap_size() / PAGE_SIZE + paging_count_tables(kernel_space.root);
}

void memtest_run(const char *cmdline)
{
    if (strcmp(cmdline, "test=memory") != 0)
        return;
    test_pmm();
    test_vmm();
    test_heap();
    /* Again, now that the heap and page tables have been through a lot. */
    test_pmm();
    kprintf("memtest: all passed\n");
}
