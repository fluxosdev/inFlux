#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/process.h"
#include "abi/syscall.h"
#include "mm/vmm.h"
#include "proc/thread.h"

struct console;
struct file;
struct interrupt_frame;

#define MAX_OPEN_FILES 64
#define STANDARD_FILES 3 /* input, output and errors */

/* A running program: an address space, open files, and the one thread that runs in it. */
struct process {
    int id;
    int group; /* the id of the first process in it; Ctrl-C kills a whole group */
    char name[THREAD_NAME_SIZE];
    struct address_space space;
    uint64_t entry, stack_pointer; /* where user mode starts */
    struct console *console; /* the one it was started on, or NULL */

    /* Used only by the process itself. */
    uint64_t memory_end; /* of the program and what it has allocated since */
    struct file *files[MAX_OPEN_FILES];
    char *working_directory; /* a normalised absolute path, on the heap */
    struct file *directory;  /* the same, kept open so that nobody can unmount it */

    /* Protected by the lock in process.c. A process that has exited is kept until its
     * parent asks for the status, or is gone itself. */
    struct process *parent; /* NULL if nobody is going to ask */
    struct process *children;
    struct process *next_sibling;
    struct wait_queue child_exited;
    bool exited;
    int status;

    /* The same, for those that have not exited yet. */
    struct process *next_running;
    struct thread *thread; /* NULL before it has run for the first time */
    bool killed;           /* so it must not return to user mode any more */
};

/* The arguments of a new process, packed one after another. */
struct process_arguments {
    int count;
    size_t size;
    char strings[MAX_ARGUMENT_BYTES];
};

/* Append one argument. Returns 0 or -E2BIG. */
int process_add_argument(struct process_arguments *arguments, const char *argument);

/*
 * Start the program in the file `path`. It gets references of its own to `files` as its
 * standard files. Its parent is the calling process, whose working directory it inherits, or the
 * kernel if there is none, and then it starts in the root directory. It runs on the console that
 * its input comes from, or else on that of its parent. For `group` see GROUP_INHERIT. Returns the
 * id of the new process or a negated error number, which is -ESRCH if there is no such group.
 */
int process_spawn(const char *path, const struct process_arguments *arguments,
                  struct file *const files[STANDARD_FILES], int group);

/* Wait until a child exits: the one with the given id, or any if it is -1. Returns its id,
 * -ECHILD if there is no such child, or -EINTR if the calling process is being killed. Without
 * `block` it does not wait, and returns 0 if no such child has exited yet. */
int process_wait(int id, int *status, bool block);

/* The running process, or NULL in a kernel thread. */
struct process *process_current(void);

_Noreturn void process_exit(int status);

/*
 * Kill all processes of a group. They are gone once they next would return to user mode;
 * waiting for time to pass, input or a child is cut short for that. What the kernel itself
 * started is exempt, as the system could not go on without it. Returns 0, or -ESRCH if there
 * was nothing to kill. Can be called by interrupt handlers.
 */
int process_kill_group(int group);

/* The same for a single process. If it is exempt, this returns -EPERM. */
int process_kill(int id);

/* The same for all processes that run on a console. */
void process_kill_all_on(const struct console *console);

/* Describe the process with the lowest id after the given one. Returns 1, or 0 if there is none. */
int process_get_info(int after, struct process_info *info);

/* Give the running process more memory, which is zero. Returns its address, which is right after
 * what it had before, or a negated error number. */
int64_t process_grow(uint64_t size);

/* Take memory away from the running process, which has to be whole pages that it has. */
int64_t process_shrink(uint64_t start, uint64_t size);

/* Called on the way back to user mode, with interrupts enabled or not. Does not return if the
 * running process has been killed. */
void process_check_killed(void);

/* Kill the running process because of an exception in user mode. */
_Noreturn void process_fault(const struct interrupt_frame *frame);
