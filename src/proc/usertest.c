#include "proc/usertest.h"

#include <stddef.h>

#include "arch/x86_64/cpu.h"
#include "drivers/console.h"
#include "fs/vfs.h"
#include "kernel/panic.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/memtest.h"
#include "proc/process.h"
#include "proc/thread.h"

#define ROUNDS 3

/* Run it with up to two arguments, and see to it that all goes well. */
static void run_program(const char *mode, const char *argument)
{
    static struct process_arguments arguments;
    arguments.count = 0;
    arguments.size = 0;
    process_add_argument(&arguments, "usertest");
    if (mode)
        process_add_argument(&arguments, mode);
    if (argument)
        process_add_argument(&arguments, argument);

    struct file *console;
    if (console_open(&console) != 0)
        panic("usertest: cannot open the console");
    struct file *files[STANDARD_FILES] = { console, console, console };
    int pid = process_spawn("/bin/usertest", &arguments, files, GROUP_FOREGROUND);
    vfs_close(console);
    if (pid < 0)
        panic("usertest: cannot start /bin/usertest (error %d)", -pid);

    int status;
    if (process_wait(pid, &status, true) != pid || status != 0)
        panic("usertest: failed with status %#x", status);
}

/* Press Ctrl-C and then type a text, with nothing in between even if somebody uses the keyboard. */
static void interrupt_and_type(const char *text)
{
    uint64_t flags = interrupts_save();
    console_input(console_main(), &(char){ 'C' & 0x1F }, 1);
    console_input(console_main(), text, strlen(text));
    interrupts_restore(flags);
}

/* Ctrl-C drops all that was typed before, also the rest of a line that was read in part. */
static void test_typing(void)
{
    interrupt_and_type("one two\nthree\n");
    run_program("read-typed", "one");
    interrupt_and_type("four\n");
    run_program("read-typed", "four\n");
    kprintf("typing ok\n");
}

void usertest_run(const char *cmdline)
{
    if (strcmp(cmdline, "test=user") != 0)
        return;

    unsigned threads = thread_count();
    size_t frames = 0, bytes = 0;
    /* The first round can leave something behind for the others to use; after that, nothing may
     * be lost. */
    for (int round = 0; round < ROUNDS; round++) {
        run_program(NULL, NULL);
        test_typing();
        while (thread_count() > threads)
            thread_sleep(1);
        if (round == 0) {
            frames = memtest_count_frames();
            bytes = heap_check();
        }
    }
    if (heap_check() != bytes)
        panic("usertest: %ld bytes of heap leaked", (long)(heap_check() - bytes));
    if (memtest_count_frames() != frames)
        panic("usertest: %ld frames leaked", (long)(frames - memtest_count_frames()));
    kprintf("usertest: all passed\n");
}
