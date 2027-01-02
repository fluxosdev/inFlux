#include "kernel/boot.h"

#include "kernel/panic.h"

/*
 * Limine scans the loaded image for these structures and fills in the `response`
 * pointers before jumping to _start. They are volatile because, as far as the
 * compiler can tell, nothing ever writes to them.
 */
#define LIMINE_REQUEST __attribute__((used, section(".limine_requests"))) static volatile

__attribute__((used, section(".limine_requests_start")))
static volatile uint64_t requests_start[] = LIMINE_REQUESTS_START_MARKER;

LIMINE_REQUEST uint64_t base_revision[] = LIMINE_BASE_REVISION(6);

LIMINE_REQUEST struct limine_bootloader_info_request bootloader_info_request = {
    .id = LIMINE_BOOTLOADER_INFO_REQUEST_ID,
};

LIMINE_REQUEST struct limine_executable_cmdline_request cmdline_request = {
    .id = LIMINE_EXECUTABLE_CMDLINE_REQUEST_ID,
};

LIMINE_REQUEST struct limine_hhdm_request hhdm_request = {
    .id = LIMINE_HHDM_REQUEST_ID,
};

LIMINE_REQUEST struct limine_executable_address_request address_request = {
    .id = LIMINE_EXECUTABLE_ADDRESS_REQUEST_ID,
};

LIMINE_REQUEST struct limine_memmap_request memmap_request = {
    .id = LIMINE_MEMMAP_REQUEST_ID,
};

LIMINE_REQUEST struct limine_framebuffer_request framebuffer_request = {
    .id = LIMINE_FRAMEBUFFER_REQUEST_ID,
};

LIMINE_REQUEST struct limine_rsdp_request rsdp_request = {
    .id = LIMINE_RSDP_REQUEST_ID,
};

/* Without this, the bootloader does not start the other CPUs. */
LIMINE_REQUEST struct limine_mp_request mp_request = {
    .id = LIMINE_MP_REQUEST_ID,
};

LIMINE_REQUEST struct limine_executable_file_request file_request = {
    .id = LIMINE_EXECUTABLE_FILE_REQUEST_ID,
};

/* Have the bootloader load a file from the directory the kernel is in. It is only on the CD, and not
 * where inFlux has been installed. */
static struct limine_internal_module initramfs_module = {
    .path = "initramfs.tar",
    .string = "",
};

static struct limine_internal_module *internal_modules[] = { &initramfs_module };

LIMINE_REQUEST struct limine_module_request module_request = {
    .id = LIMINE_MODULE_REQUEST_ID,
    .revision = 1, /* the first one with internal modules */
    .internal_module_count = 1,
    .internal_modules = internal_modules,
};

__attribute__((used, section(".limine_requests_end")))
static volatile uint64_t requests_end[] = LIMINE_REQUESTS_END_MARKER;

/* Copy as much of `source` as fits, always terminating the result. */
static void copy_string(char *destination, size_t size, const char *source)
{
    size_t i = 0;
    for (; i < size - 1 && source[i]; i++)
        destination[i] = source[i];
    destination[i] = '\0';
}

static void copy_memmap(struct boot_info *info)
{
    const struct limine_memmap_response *memmap = memmap_request.response;
    if (!memmap)
        panic("boot: the bootloader provided no memory map");
    if (memmap->entry_count > BOOT_MAX_MEMMAP_ENTRIES)
        panic("boot: %lu memory map entries, but only %d are supported",
              memmap->entry_count, BOOT_MAX_MEMMAP_ENTRIES);
    info->memmap_count = memmap->entry_count;
    for (size_t i = 0; i < info->memmap_count; i++)
        info->memmap[i] = *memmap->entries[i];
}

static void copy_modes(struct boot_info *info, const struct limine_framebuffer *source)
{
    for (uint64_t i = 0; i < source->mode_count && info->mode_count < BOOT_MAX_MODES; i++) {
        const struct limine_video_mode *mode = source->modes[i];
        if (mode->bpp == 32 && mode->memory_model == LIMINE_FRAMEBUFFER_RGB)
            info->modes[info->mode_count++] =
                (struct boot_mode){ (uint32_t)mode->width, (uint32_t)mode->height };
    }
}

static void copy_framebuffer(struct boot_info *info)
{
    const struct limine_framebuffer_response *response = framebuffer_request.response;
    if (!response || response->framebuffer_count == 0) {
        info->framebuffer.address = 0;
        return;
    }
    const struct limine_framebuffer *source = response->framebuffers[0];
    info->framebuffer.address = (uint64_t)source->address;
    info->framebuffer.width = source->width;
    info->framebuffer.height = source->height;
    info->framebuffer.pitch = source->pitch;
    info->framebuffer.bpp = source->bpp;
    info->framebuffer.red_mask_size = source->red_mask_size;
    info->framebuffer.red_mask_shift = source->red_mask_shift;
    info->framebuffer.green_mask_size = source->green_mask_size;
    info->framebuffer.green_mask_shift = source->green_mask_shift;
    info->framebuffer.blue_mask_size = source->blue_mask_size;
    info->framebuffer.blue_mask_shift = source->blue_mask_shift;
    if (response->revision >= 1)
        copy_modes(info, source);
    if (source->edid && source->edid_size >= sizeof(info->edid))
        __builtin_memcpy(info->edid, source->edid, sizeof(info->edid));
}

void boot_info_init(struct boot_info *info)
{
    if (!LIMINE_BASE_REVISION_SUPPORTED(base_revision))
        panic("boot: the bootloader does not support Limine base revision 6");

    const struct limine_bootloader_info_response *loader = bootloader_info_request.response;
    copy_string(info->bootloader_name, sizeof(info->bootloader_name),
                loader ? loader->name : "unknown bootloader");
    copy_string(info->bootloader_version, sizeof(info->bootloader_version),
                loader ? loader->version : "");

    const struct limine_executable_cmdline_response *cmdline = cmdline_request.response;
    copy_string(info->cmdline, sizeof(info->cmdline), cmdline ? cmdline->cmdline : "");

    const struct limine_hhdm_response *hhdm = hhdm_request.response;
    if (!hhdm)
        panic("boot: the bootloader provided no direct map");
    info->hhdm_offset = hhdm->offset;

    const struct limine_executable_address_response *address = address_request.response;
    if (!address)
        panic("boot: the bootloader did not say where it loaded the kernel");
    info->kernel_phys_base = address->physical_base;
    info->kernel_virt_base = address->virtual_base;

    const struct limine_rsdp_response *rsdp = rsdp_request.response;
    info->acpi_address = rsdp ? (uint64_t)rsdp->address : 0;

    info->processors = mp_request.response;

    /* Internal modules come before any that are listed in limine.conf. */
    const struct limine_module_response *modules = module_request.response;
    if (modules && modules->revision >= 1 && modules->module_count > 0) {
        info->initramfs_address = (uint64_t)modules->modules[0]->address;
        info->initramfs_size = modules->modules[0]->size;
    }

    const struct limine_executable_file_response *file = file_request.response;
    _Static_assert(sizeof(file->executable_file->gpt_part_uuid) == sizeof(info->partition_id),
                   "size of the id of a partition");
    if (file)
        __builtin_memcpy(info->partition_id, &file->executable_file->gpt_part_uuid,
                         sizeof(info->partition_id));

    copy_memmap(info);
    copy_framebuffer(info);
}
