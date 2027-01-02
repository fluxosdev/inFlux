#pragma once

#include <stddef.h>
#include <stdint.h>

#include <limine.h>

#define BOOT_MAX_MEMMAP_ENTRIES 256
#define BOOT_MAX_MODES          128
#define BOOT_EDID_SIZE          128

/* What the bootloader told us. This is a full copy: but for one exception, nothing in it points
 * into bootloader-reclaimable memory. */
struct boot_info {
    char bootloader_name[32];
    char bootloader_version[32];
    char cmdline[256];

    uint64_t hhdm_offset;      /* virtual address of physical address 0 */
    uint64_t kernel_phys_base; /* where the kernel image was loaded */
    uint64_t kernel_virt_base;

    struct limine_memmap_entry memmap[BOOT_MAX_MEMMAP_ENTRIES]; /* sorted by base */
    size_t memmap_count;

    /* The archive with the initial files, in page frames of its own. */
    uint64_t initramfs_address; /* virtual, in the direct map; 0 if there is none */
    uint64_t initramfs_size;

    /* The id of the partition that the kernel was loaded from, or all zero if it has none. If there
     * is no archive, the files are there. */
    uint8_t partition_id[16];

    uint64_t acpi_address; /* virtual, of the tables of the firmware; 0 if there are none */

    /* The CPUs, for smp_prepare(), or NULL if that is not known. This is the exception: it must not
     * be used any more after pmm_reclaim_bootloader(). */
    const struct limine_mp_response *processors;

    /* The address is 0 if there is no framebuffer. */
    struct {
        uint64_t address; /* virtual, in the direct map */
        uint64_t width, height;
        uint64_t pitch; /* bytes per row */
        uint16_t bpp;
        uint8_t red_mask_size, red_mask_shift;
        uint8_t green_mask_size, green_mask_shift;
        uint8_t blue_mask_size, blue_mask_shift;
    } framebuffer;

    /* The resolutions that the firmware offers with 32 bits per pixel. Some can be there twice. */
    struct boot_mode {
        uint32_t width, height;
    } modes[BOOT_MAX_MODES];
    size_t mode_count;

    /* What the monitor says about itself, or all zero; see drivers/edid.h. */
    uint8_t edid[BOOT_EDID_SIZE];
};

/* Collect the bootloader's responses. Panics if a required one is missing. */
void boot_info_init(struct boot_info *info);
