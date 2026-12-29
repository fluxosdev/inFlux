#include "proc/usertest.h"

#include <stddef.h>

#include "drivers/console.h"
#include "fs/vfs.h"
#include "kernel/panic.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/pmm.h"
#include "proc/process.h"
#include "proc/thread.h"

#define ROUNDS 3

static void run_program(void)
{
    static struct process_arguments arguments;
    arguments.count = 0;
    arguments.size = 0;
    process_add_argument(&arguments, "usertest");

    struct file *console;
    if (console_open(&console) != 0)
        panic("usertest: cannot open the console");
    struct file *files[STANDARD_FILES] = { console, console, console };
    int pid = process_spawn("/bin/usertest", &arguments, files, "/", GROUP_FOREGROUND);
    vfs_close(console);
    if (pid < 0)
        panic("usertest: cannot start /bin/usertest (error %d)", -pid);

    int status;
    if (process_wait(pid, &status, true) != pid || status != 0)
        panic("usertest: failed with status %#x", status);
}

void usertest_run(const char *cmdline)
{
    if (strcmp(cmdline, "test=user") != 0)
        return;

    unsigned threads = thread_count();
    size_t frames = 0, bytes = 0;
    /* The first round also makes the heap grow; after that, nothing may be lost. */
    for (int round = 0; round < ROUNDS; round++) {
        run_program();
        while (thread_count() > threads)
            thread_sleep(1);
        if (round == 0) {
            frames = pmm_free_frames();
            bytes = heap_check();
        }
    }
    if (heap_check() != bytes)
        panic("usertest: %ld bytes of heap leaked", (long)(heap_check() - bytes));
    if (pmm_free_frames() != frames)
        panic("usertest: %ld frames leaked", (long)(frames - pmm_free_frames()));
    kprintf("usertest: all passed\n");
}
