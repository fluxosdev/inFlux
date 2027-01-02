#include "mm/vmm.h"

#include <stddef.h>

#include "arch/x86_64/cpu.h"
#include "arch/x86_64/smp.h"
#include "kernel/boot.h"
#include "kernel/panic.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/memory.h"
#include "mm/pmm.h"

#define UNMAP_BATCH 16 /* pages */

struct address_space kernel_space;

/* linker.ld; all page-aligned */
extern const char __text_start[], __text_end[];
extern const char __rodata_start[], __rodata_end[];
extern const char __data_start[], __kernel_end[];

/* entry.asm; one page below the boot stack */
extern const char boot_stack_guard[];

/* Map a physically contiguous range into the kernel's address space. */
static void map_range(uint64_t virt, uint64_t phys, uint64_t size, unsigned flags)
{
    while (size > 0) {
        uint64_t step = PAGE_SIZE;
        if ((virt | phys) % LARGE_PAGE_SIZE == 0 && size >= LARGE_PAGE_SIZE)
            step = LARGE_PAGE_SIZE;
        if (!paging_map(kernel_space.root, virt, phys, step, flags))
            panic("vmm: out of memory while building the kernel page tables");
        virt += step;
        phys += step;
        size -= step;
    }
}

static void map_image(const struct boot_info *boot, const char *start, const char *end,
                      unsigned flags)
{
    uint64_t virt = (uint64_t)start;
    uint64_t phys = virt - boot->kernel_virt_base + boot->kernel_phys_base;
    map_range(virt, phys, (uint64_t)(end - start), flags);
}

/* Map the same kinds of memory as the bootloader's direct map. Returns the end of the
 * highest region. */
static uint64_t map_physical_memory(const struct boot_info *boot)
{
    uint64_t mapped_end = 0;
    for (size_t i = 0; i < boot->memmap_count; i++) {
        const struct limine_memmap_entry *entry = &boot->memmap[i];
        unsigned flags = PAGE_WRITE | PAGE_NOEXEC;

        switch (entry->type) {
        case LIMINE_MEMMAP_FRAMEBUFFER:
            flags |= PAGE_WRITE_COMBINING;
            break;
        case LIMINE_MEMMAP_USABLE:
        case LIMINE_MEMMAP_BOOTLOADER_RECLAIMABLE:
        case LIMINE_MEMMAP_EXECUTABLE_AND_MODULES:
        case LIMINE_MEMMAP_ACPI_RECLAIMABLE:
        case LIMINE_MEMMAP_ACPI_NVS:
        case LIMINE_MEMMAP_RESERVED_MAPPED:
            break;
        default:
            continue;
        }

        /* Firmware regions can overlap and need not be page-aligned, so skip
         * whatever an earlier entry already covered. */
        uint64_t start = align_down(entry->base, PAGE_SIZE);
        uint64_t end = align_up(entry->base + entry->length, PAGE_SIZE);
        if (start < mapped_end)
            start = mapped_end;
        if (start >= end)
            continue;
        map_range(hhdm_offset + start, start, end - start, flags);
        mapped_end = end;
    }
    return mapped_end;
}

void vmm_init(const struct boot_info *boot)
{
    if (!(rdmsr(MSR_EFER) & EFER_NXE))
        panic("vmm: this CPU does not support no-execute pages");

    kernel_space.root = paging_create_root();
    if (!kernel_space.root)
        panic("vmm: out of memory while building the kernel page tables");

    uint64_t physical_end = map_physical_memory(boot);
    if (hhdm_offset + physical_end > KERNEL_HEAP_BASE)
        panic("vmm: the direct map runs into the kernel heap");

    map_image(boot, __text_start, __text_end, 0);
    map_image(boot, __rodata_start, __rodata_end, PAGE_NOEXEC);
    /* Leave the guard page out, so overflowing the boot stack faults at once. */
    map_image(boot, __data_start, boot_stack_guard, PAGE_WRITE | PAGE_NOEXEC);
    map_image(boot, boot_stack_guard + PAGE_SIZE, __kernel_end, PAGE_WRITE | PAGE_NOEXEC);

    /* Processes copy the top-level entries of these when they are created, so the entries
     * have to exist by then. */
    if (!paging_reserve(kernel_space.root, KERNEL_HEAP_BASE) ||
        !paging_reserve(kernel_space.root, KERNEL_STACKS_BASE) ||
        !paging_reserve(kernel_space.root, KERNEL_DEVICES_BASE))
        panic("vmm: out of memory while building the kernel page tables");

    paging_activate(kernel_space.root);
    kprintf("vmm: kernel page tables active, direct map at %#lx\n", hhdm_offset);
}

bool address_space_create(struct address_space *space)
{
    *space = (struct address_space){ .root = paging_create_user_root(kernel_space.root) };
    return space->root != 0;
}

void address_space_destroy(struct address_space *space)
{
    paging_destroy_user_root(space->root);
    space->root = 0;
}

/* The lock is taken for one page at a time, so that interrupts do not stay disabled for
 * the whole of a large request. */
static bool map_page(struct address_space *space, uint64_t virt, uint64_t phys, unsigned flags)
{
    uint64_t interrupts = spin_lock(&space->lock);
    bool mapped = paging_map(space->root, virt, phys, PAGE_SIZE, flags);
    spin_unlock(&space->lock, interrupts);
    return mapped;
}

static uint64_t unmap_page(struct address_space *space, uint64_t virt)
{
    uint64_t interrupts = spin_lock(&space->lock);
    uint64_t phys = paging_unmap(space->root, virt);
    spin_unlock(&space->lock, interrupts);
    return phys;
}

bool vmm_alloc(struct address_space *space, uint64_t virt, uint64_t size, unsigned flags)
{
    for (uint64_t offset = 0; offset < size; offset += PAGE_SIZE) {
        uint64_t phys = pmm_alloc();
        /* User mode must not see what the frame was last used for. */
        if (phys && flags & PAGE_USER)
            memset(phys_to_virt(phys), 0, PAGE_SIZE);
        if (phys && map_page(space, virt + offset, phys, flags)) {
            __atomic_add_fetch(&space->pages, 1, __ATOMIC_RELAXED);
            continue;
        }
        if (phys)
            pmm_free(phys);
        vmm_free(space, virt, offset);
        return false;
    }
    return true;
}

void vmm_free(struct address_space *space, uint64_t virt, uint64_t size)
{
    while (size > 0) {
        uint64_t frames[UNMAP_BATCH];
        size_t count = 0;
        for (; count < UNMAP_BATCH && size > 0; count++) {
            frames[count] = unmap_page(space, virt);
            virt += PAGE_SIZE;
            size -= PAGE_SIZE;
        }
        /* Other CPUs can still know where the kernel's pages were, and so can this one, if the
         * thread was on another one before. Those of a process are only used by its one thread, and
         * a CPU forgets them when it switches to another thread. */
        if (space == &kernel_space)
            smp_flush_tlbs();
        for (size_t i = 0; i < count; i++)
            pmm_free(frames[i]);
        __atomic_sub_fetch(&space->pages, count, __ATOMIC_RELAXED);
    }
}

void vmm_free_with_tables(struct address_space *space, uint64_t virt, uint64_t size)
{
    vmm_free(space, virt, size);
    for (uint64_t at = align_down(virt, LARGE_PAGE_SIZE); at < virt + size;
         at += LARGE_PAGE_SIZE) {
        uint64_t interrupts = spin_lock(&space->lock);
        paging_free_table(space->root, at);
        spin_unlock(&space->lock, interrupts);
    }
}

static void *map_device(uint64_t phys, uint64_t size, unsigned caching)
{
    static uint64_t next = KERNEL_DEVICES_BASE;
    uint64_t start = align_down(phys, PAGE_SIZE);
    uint64_t length = align_up(phys + size, PAGE_SIZE) - start;
    uint64_t virt = __atomic_fetch_add(&next, length, __ATOMIC_RELAXED);
    if (virt + length > KERNEL_DEVICES_BASE + KERNEL_DEVICES_SIZE)
        return NULL;
    for (uint64_t offset = 0; offset < length; offset += PAGE_SIZE) {
        if (!map_page(&kernel_space, virt + offset, start + offset,
                      PAGE_WRITE | PAGE_NOEXEC | caching))
            return NULL;
    }
    return (void *)(virt + (phys - start));
}

volatile void *vmm_map_device(uint64_t phys, uint64_t size)
{
    return map_device(phys, size, PAGE_UNCACHED);
}

void *vmm_map_picture(uint64_t phys, uint64_t size)
{
    return map_device(phys, size, PAGE_WRITE_COMBINING);
}
