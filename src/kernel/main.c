#include <stdint.h>

#include "abi/errno.h"
#include "abi/version.h"
#include "arch/x86_64/cpu.h"
#include "arch/x86_64/idt.h"
#include "arch/x86_64/irq.h"
#include "arch/x86_64/pci.h"
#include "arch/x86_64/power.h"
#include "arch/x86_64/smp.h"
#include "arch/x86_64/timer.h"
#include "arch/x86_64/usermode.h"
#include "drivers/ahci.h"
#include "drivers/block.h"
#include "drivers/bochs.h"
#include "drivers/console.h"
#include "drivers/hda/hda.h"
#include "drivers/ide.h"
#include "drivers/ne2000.h"
#include "drivers/nvme.h"
#include "drivers/ps2.h"
#include "drivers/radeon/radeon.h"
#include "drivers/rtl8111.h"
#include "drivers/screen.h"
#include "drivers/serial.h"
#include "drivers/usb/usb.h"
#include "fs/disktest.h"
#include "fs/fstest.h"
#include "fs/initramfs.h"
#include "fs/mount.h"
#include "fs/tmpfs.h"
#include "fs/vfs.h"
#include "kernel/boot.h"
#include "kernel/crashtest.h"
#include "kernel/panic.h"
#include "kernel/random.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/memtest.h"
#include "mm/pmm.h"
#include "mm/vmm.h"
#include "net/interface.h"
#include "net/nettest.h"
#include "proc/process.h"
#include "proc/schedtest.h"
#include "proc/thread.h"
#include "proc/usertest.h"

_Noreturn void kmain(void); /* called from entry.asm */

#define ROOT_TIMEOUT 10000 /* milliseconds to wait for the disk with the root directory */

static struct boot_info boot;

static void on_breakpoint(struct interrupt_frame *frame)
{
    kprintf("idt: breakpoint at %016lx, resuming\n", frame->rip);
}

/* The files are in an archive that has been loaded together with the kernel, and stay in memory. */
static void unpack_root(void)
{
    struct inode *root = tmpfs_create();
    if (!root)
        panic("Out of memory while creating the root file system");
    vfs_mount_root(root);
    initramfs_unpack((const void *)boot.initramfs_address, boot.initramfs_size);
    pmm_reclaim_module(boot.initramfs_address - boot.hhdm_offset, boot.initramfs_size);
}

static void find_devices(void)
{
    pci_init();
    bochs_init();
    ide_init();
    ahci_init();
    nvme_init();
    usb_init();
    struct block_device *disk = block_get(0);
    if (!disk)
        kprintf("block: no disks found\n");
    block_put(disk);
    net_init();
    ne2000_init();
    rtl8111_init();
    hda_init();
    radeon_init();
}

/* The files are on the partition that the kernel has been loaded from. */
static void mount_root(void)
{
    static const uint8_t none[PARTITION_ID_SIZE];
    if (memcmp(boot.partition_id, none, sizeof(none)) == 0)
        panic("There is no initramfs.tar beside the kernel, and no GPT partition with files");
    char name[DISK_NAME_SIZE];
    uint64_t end = timer_ticks() + ROOT_TIMEOUT;
    while (!block_find_id(boot.partition_id, name)) {
        if (timer_ticks() >= end)
            panic("Cannot find the partition that inFlux was started from. Is there a driver?");
        thread_pause(100); /* a USB disk can take some time */
    }
    int error = mount_root_disk(name);
    if (error)
        panic("Cannot mount %s, which has the files of inFlux (error %d)", name, -error);
    kprintf("vfs: the root directory is on %s\n", name);

    /* What is there is not worth keeping, and would only wear out the disk. */
    error = vfs_mkdir("/tmp");
    struct inode *temporary = tmpfs_create();
    if (!error || error == -EEXIST)
        error = temporary ? mount_directory(temporary, "/tmp") : -ENOMEM;
    if (error)
        kprintf("vfs: /tmp stays on the disk (error %d)\n", -error);
}

/* Start the first program, and wait for it forever. */
_Noreturn static void run_init(void)
{
    static struct process_arguments arguments;
    process_add_argument(&arguments, "init");
    if (strcmp(boot.cmdline, "text") == 0)
        process_add_argument(&arguments, "text");

    struct file *console;
    int error = console_open(&console);
    if (error)
        panic("Cannot open the console (error %d)", -error);
    struct file *files[STANDARD_FILES] = { console, console, console };
    int pid = process_spawn("/bin/init", &arguments, files, GROUP_FOREGROUND);
    if (pid < 0)
        panic("Cannot start /bin/init (error %d)", -pid);
    vfs_close(console);

    int status = 0;
    process_wait(pid, &status, true);
    panic("/bin/init exited with status %#x", status);
}

_Noreturn void kmain(void)
{
    /* First get to where everything, including a panic, can be seen on the screen. */
    serial_init();
    smp_init();
    idt_init();
    interrupt_register(VECTOR_BREAKPOINT, on_breakpoint);
    boot_info_init(&boot);
    screen_init(&boot);

    kprintf("\ninFlux v" INFLUX_VERSION " kernel\n");
    kprintf("gdt: loaded, TSS active\n");
    kprintf("idt: %d vectors installed\n", IDT_VECTORS);
    kprintf("boot: %s %s, command line \"%s\"\n",
            boot.bootloader_name, boot.bootloader_version, boot.cmdline);
    if (boot.framebuffer.address)
        kprintf("boot: framebuffer %lux%lu, %u bpp at %#lx\n",
                boot.framebuffer.width, boot.framebuffer.height,
                boot.framebuffer.bpp, boot.framebuffer.address);
    else
        kprintf("boot: no framebuffer\n");

    pmm_init(&boot);
    vmm_init(&boot);
    smp_prepare(&boot);
    pmm_reclaim_bootloader(&boot);

    /* Prove that an exception can be taken and returned from. */
    __asm__ volatile("int3");

    memtest_run(boot.cmdline);

    usermode_init();
    irq_init();
    sched_init();
    timer_init();
    power_init(&boot);
    ps2_init();
    screen_start();
    random_init();
    interrupts_enable();

    if (boot.initramfs_address)
        unpack_root();
    find_devices();
    if (!boot.initramfs_address)
        mount_root();
    smp_start();

    schedtest_run(boot.cmdline);
    fstest_run(boot.cmdline);
    disktest_run(boot.cmdline);
    nettest_run(boot.cmdline);
    usertest_run(boot.cmdline);
    crashtest_run(boot.cmdline);

    run_init();
}
