#include "proc/process.h"

#include <stdarg.h>

#include "abi/errno.h"
#include "arch/x86_64/cpu.h"
#include "arch/x86_64/idt.h"
#include "arch/x86_64/timer.h"
#include "arch/x86_64/usermode.h"
#include "drivers/console.h"
#include "fs/vfs.h"
#include "kernel/panic.h"
#include "lib/format.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/memory.h"
#include "mm/pmm.h"
#include "mm/usercopy.h"
#include "proc/elf.h"

static struct spinlock lock; /* protects the family relations and exit states */
static struct process kernel; /* stands in as the parent of what the kernel starts */
static struct process *running; /* all that have not exited, linked by next_running */
static int last_id;

struct process *process_current(void)
{
    return thread_current()->process;
}

static struct process *current_or_kernel(void)
{
    struct process *process = process_current();
    return process ? process : &kernel;
}

/* --- Creation -------------------------------------------------------------- */

int process_add_argument(struct process_arguments *arguments, const char *argument)
{
    size_t size = strlen(argument) + 1;
    if (arguments->count == MAX_ARGUMENTS || size > MAX_ARGUMENT_BYTES - arguments->size)
        return -E2BIG;
    memcpy(arguments->strings + arguments->size, argument, size);
    arguments->size += size;
    arguments->count++;
    return 0;
}

/* The strings, the words below them, and what is lost by aligning those and then the stack. */
_Static_assert(MAX_ARGUMENT_BYTES + (1 + MAX_ARGUMENTS + 2) * sizeof(uint64_t) + 16 + PAGE_SIZE <=
               USER_ARGUMENTS_SIZE, "there must be room for all arguments");

/*
 * Lay out the initial stack as the System V ABI wants it, from the stack pointer upwards:
 * the argument count, the argument pointers, NULL, the (empty) environment, NULL, and then
 * the strings. The program can use USER_STACK_SIZE bytes below that.
 */
static int set_up_stack(struct process *process, const struct process_arguments *arguments)
{
    uint64_t strings = USER_END - arguments->size;
    size_t words_size = (1 + (size_t)arguments->count + 2) * sizeof(uint64_t);
    uint64_t stack_pointer = align_down(strings - words_size, 16);
    uint64_t base = align_down(stack_pointer, PAGE_SIZE) - USER_STACK_SIZE;
    if (!vmm_alloc(&process->space, base, USER_END - base,
                   PAGE_USER | PAGE_WRITE | PAGE_NOEXEC))
        return -ENOMEM;

    uint64_t *words = kmalloc(words_size);
    if (!words)
        return -ENOMEM;
    size_t count = 0;
    words[count++] = (uint64_t)arguments->count;
    const char *string = arguments->strings;
    for (int i = 0; i < arguments->count; i++) {
        words[count++] = strings + (uint64_t)(string - arguments->strings);
        string += strlen(string) + 1;
    }
    words[count++] = 0;
    words[count++] = 0;

    bool written =
        address_space_write(&process->space, strings, arguments->strings, arguments->size) &&
        address_space_write(&process->space, stack_pointer, words, words_size);
    kfree(words);
    process->stack_pointer = stack_pointer;
    return written ? 0 : -EFAULT;
}

/* First code of the new thread, still in the kernel. */
static void run_process(void *argument)
{
    struct process *process = argument;
    uint64_t flags = spin_lock(&lock);
    process->thread = thread_current();
    spin_unlock(&lock, flags);
    process_check_killed();
    enter_user_mode(process->entry, process->stack_pointer);
}

static void set_name(struct process *process, const char *path)
{
    const char *name = path;
    for (const char *c = path; *c; c++) {
        if (*c == '/' && c[1])
            name = c + 1;
    }
    size_t length = strlen(name);
    if (length >= sizeof(process->name))
        length = sizeof(process->name) - 1;
    memcpy(process->name, name, length); /* the rest is zero already */
}

static int inherit_directory(struct process *process)
{
    const struct process *parent = process_current();
    const char *path = parent ? parent->working_directory : "/";
    process->working_directory = kmalloc(strlen(path) + 1);
    if (!process->working_directory)
        return -ENOMEM;
    strcpy(process->working_directory, path);
    if (!parent)
        return vfs_open(path, O_RDONLY, &process->directory);
    vfs_share(parent->directory); /* the path may not lead there any more */
    process->directory = parent->directory;
    return 0;
}

static void set_console(struct process *process)
{
    const struct process *parent = process_current();
    process->console = console_from_file(process->files[0]);
    if (!process->console && parent)
        process->console = parent->console;
    if (process->console)
        console_get(process->console);
}

static int load_program(struct process *process, const char *path,
                        const struct process_arguments *arguments)
{
    struct file *file;
    int error = vfs_open(path, O_RDONLY, &file);
    if (error)
        return error;
    error = elf_load(file, &process->space, &process->entry, &process->memory_end);
    vfs_close(file);
    return error ? error : set_up_stack(process, arguments);
}

/* Join the group of another child of the parent. Those stay around until the parent asks for
 * their status, so the group cannot have been forgotten. Needs the lock. */
static bool join_group(struct process *process, int group)
{
    bool found = false;
    for (struct process *child = process->parent->children; child; child = child->next_sibling) {
        if (child->group != group)
            continue;
        found = true;
        process->group = group;
        process->killed |= child->killed; /* we were only a bit late */
    }
    return found;
}

/* Returns 0 or -ESRCH. */
static int add_to_lists(struct process *process, int group)
{
    uint64_t flags = spin_lock(&lock);
    process->id = ++last_id;
    process->parent = current_or_kernel();
    if (group > 0) {
        if (!join_group(process, group)) {
            spin_unlock(&lock, flags);
            return -ESRCH;
        }
    } else if (group == GROUP_INHERIT) {
        process->group = process->parent->group;
        process->killed = process->parent->killed; /* while it was starting us */
    } else {
        process->group = process->id;
    }
    if (process->console && console_is_closed(process->console))
        process->killed = true;
    process->next_running = running;
    running = process;
    process->next_sibling = process->parent->children;
    process->parent->children = process;
    spin_unlock(&lock, flags);
    return 0;
}

/* Needs the lock. */
static void remove_from_parent(struct process *process)
{
    struct process **link = &process->parent->children;
    while (*link != process)
        link = &(*link)->next_sibling;
    *link = process->next_sibling;
}

/* Needs the lock. */
static void remove_from_running(struct process *process)
{
    struct process **link = &running;
    while (*link != process)
        link = &(*link)->next_running;
    *link = process->next_running;
}

/* Free what only the process itself uses. The structure stays, for its parent. */
static void free_resources(struct process *process)
{
    for (int i = 0; i < MAX_OPEN_FILES; i++) {
        if (process->files[i])
            vfs_close(process->files[i]);
        process->files[i] = NULL;
    }
    if (process->directory)
        vfs_close(process->directory);
    process->directory = NULL;
    kfree(process->working_directory);
    process->working_directory = NULL;
    if (process->space.root)
        address_space_destroy(&process->space);
    if (process->console)
        console_put(process->console);
    process->console = NULL;
}

/* Let a complete process run. As soon as its thread exists it can also exit and, if another
 * thread of the kernel waits for it, be freed, so it is off limits after. Returns its id. */
static int start(struct process *process, int group)
{
    int error = add_to_lists(process, group);
    if (error)
        return error;
    int id = process->id;
    if (group == GROUP_FOREGROUND)
        error = process->console ? console_set_foreground(process->console, process->parent->group,
                                                          id, CONSOLE_LINE_MODE)
                                 : -ENOTTY;
    if (!error && !thread_create_in_process(process->name, run_process, process, process,
                                            &process->space))
        error = -ENOMEM;
    if (!error)
        return id;

    uint64_t flags = spin_lock(&lock);
    remove_from_parent(process);
    remove_from_running(process);
    spin_unlock(&lock, flags);
    return error;
}

int process_spawn(const char *path, const struct process_arguments *arguments,
                  struct file *const files[STANDARD_FILES], int group)
{
    if (group < GROUP_FOREGROUND)
        return -EINVAL;
    struct process *process = kmalloc(sizeof(*process));
    if (!process)
        return -ENOMEM;
    memset(process, 0, sizeof(*process));
    set_name(process, path);
    for (int i = 0; i < STANDARD_FILES; i++) {
        vfs_share(files[i]);
        process->files[i] = files[i];
    }
    set_console(process);

    int error = inherit_directory(process);
    if (!error)
        error = address_space_create(&process->space) ? load_program(process, path, arguments)
                                                      : -ENOMEM;
    int id = error ? error : start(process, group);
    if (id < 0) {
        free_resources(process);
        kfree(process);
    }
    return id;
}

/* --- Exit and wait --------------------------------------------------------- */

_Noreturn void process_exit(int status)
{
    struct process *process = process_current();
    uint64_t flags = spin_lock(&lock);
    remove_from_running(process); /* now nobody can try to kill us any more */
    spin_unlock(&lock, flags);

    thread_leave_process(); /* onto the kernel's page tables, as ours go away now */
    free_resources(process);

    flags = spin_lock(&lock);
    /* Nobody will ask for our children's status any more. */
    struct process *abandoned = NULL;
    while (process->children) {
        struct process *child = process->children;
        process->children = child->next_sibling;
        child->parent = NULL;
        if (child->exited) {
            child->next_sibling = abandoned;
            abandoned = child;
        }
    }
    process->status = status;
    process->exited = true;
    if (process->parent) {
        wait_queue_wake_all(&process->parent->child_exited);
    } else {
        process->next_sibling = abandoned;
        abandoned = process;
    }
    spin_unlock(&lock, flags); /* from here on, our parent may free us */

    while (abandoned) {
        struct process *next = abandoned->next_sibling;
        kfree(abandoned);
        abandoned = next;
    }
    thread_exit();
}

int process_wait(int id, int *status, bool block)
{
    struct process *parent = current_or_kernel();
    uint64_t flags = spin_lock(&lock);
    for (;;) {
        bool found = false;
        for (struct process *child = parent->children; child; child = child->next_sibling) {
            if (id != -1 && child->id != id)
                continue;
            found = true;
            if (!child->exited)
                continue;
            remove_from_parent(child);
            spin_unlock(&lock, flags);
            id = child->id;
            *status = child->status;
            kfree(child);
            return id;
        }
        if (!found || !block) {
            spin_unlock(&lock, flags);
            return found ? 0 : -ECHILD;
        }
        if (!wait_queue_sleep_interruptible(&parent->child_exited, &lock)) {
            spin_unlock(&lock, flags);
            return -EINTR;
        }
    }
}

/* Needs the lock. Returns whether the process can be killed. */
static bool kill_process(struct process *process)
{
    if (process->parent == &kernel)
        return false;
    process->killed = true;
    if (process->thread)
        thread_interrupt(process->thread);
    return true;
}

int process_kill_group(int group)
{
    int result = -ESRCH;
    uint64_t flags = spin_lock(&lock);
    for (struct process *process = running; process; process = process->next_running) {
        if (process->group == group && kill_process(process))
            result = 0;
    }
    spin_unlock(&lock, flags);
    return result;
}

int process_kill(int id)
{
    int result = -ESRCH;
    uint64_t flags = spin_lock(&lock);
    for (struct process *process = running; process; process = process->next_running) {
        if (process->id == id)
            result = kill_process(process) ? 0 : -EPERM;
    }
    spin_unlock(&lock, flags);
    return result;
}

void process_kill_all_on(const struct console *console)
{
    uint64_t flags = spin_lock(&lock);
    for (struct process *process = running; process; process = process->next_running) {
        if (process->console == console)
            kill_process(process);
    }
    spin_unlock(&lock, flags);
}

void process_check_killed(void)
{
    const struct process *process = process_current();
    if (!process || !__atomic_load_n(&process->killed, __ATOMIC_RELAXED))
        return;
    interrupts_enable();
    process_exit(STATUS_KILLED);
}

struct message {
    char text[160];
    size_t length;
};

static void put_in_message(char c, void *context)
{
    struct message *message = context;
    if (message->length < sizeof(message->text))
        message->text[message->length++] = c;
}

/* Print a message, also where the user of the process can see it. */
__attribute__((format(printf, 2, 3)))
static void report_fault(const struct process *process, const char *format, ...)
{
    struct message message = { .length = 0 };
    va_list args;
    va_start(args, format);
    format_text(put_in_message, &message, format, args);
    va_end(args);
    kwrite(message.text, message.length);
    if (process->console)
        console_notify(process->console, message.text, message.length);
}

_Noreturn void process_fault(const struct interrupt_frame *frame)
{
    uint64_t address = read_cr2();
    const struct process *process = process_current();
    if (frame->vector == VECTOR_PAGE_FAULT)
        report_fault(process, "%s (%d): killed by %s at RIP %#lx, address %#lx\n", process->name,
                     process->id, exception_name(frame->vector), frame->rip, address);
    else
        report_fault(process, "%s (%d): killed by %s at RIP %#lx\n", process->name, process->id,
                     exception_name(frame->vector), frame->rip);

    interrupts_enable(); /* this is now ordinary kernel code, on the thread's own stack */
    process_exit(STATUS_FAULT | (int)frame->vector);
}

/* --- Information ----------------------------------------------------------- */

_Static_assert(PROCESS_NAME_SIZE == THREAD_NAME_SIZE, "names must fit");

int process_get_info(int after, struct process_info *info)
{
    const struct process *found = NULL;
    uint64_t flags = spin_lock(&lock);
    for (const struct process *process = running; process; process = process->next_running) {
        if (process->id > after && (!found || process->id < found->id))
            found = process;
    }
    if (found) {
        /* As it is on the list, its thread has not ended. */
        const struct thread *thread = found->thread;
        enum thread_state state =
            thread ? __atomic_load_n(&thread->state, __ATOMIC_RELAXED) : THREAD_READY;
        uint64_t ticks = thread ? __atomic_load_n(&thread->cpu_ticks, __ATOMIC_RELAXED) : 0;
        *info = (struct process_info){
            .id = found->id,
            .group = found->group,
            .parent = found->parent ? found->parent->id : 0,
            .state = state == THREAD_READY || state == THREAD_RUNNING ? PROCESS_RUNNING
                                                                      : PROCESS_WAITING,
            .is_essential = found->parent == &kernel,
            .memory = __atomic_load_n(&found->space.pages, __ATOMIC_RELAXED) * PAGE_SIZE,
            .cpu_time = ticks * 1000 / TIMER_HZ,
        };
        memcpy(info->name, found->name, sizeof(info->name));
    }
    spin_unlock(&lock, flags);
    return found ? 1 : 0;
}

/* --- Memory ---------------------------------------------------------------- */

int64_t process_grow(uint64_t size)
{
    struct process *process = process_current();
    uint64_t start = process->memory_end;
    if (size > USER_PROGRAM_END - start)
        return -ENOMEM;
    size = align_up(size, PAGE_SIZE);
    if (size > pmm_free_frames() * PAGE_SIZE ||
        !vmm_alloc(&process->space, start, size, PAGE_USER | PAGE_WRITE | PAGE_NOEXEC))
        return -ENOMEM;
    process->memory_end = start + size;
    return (int64_t)start;
}

int64_t process_shrink(uint64_t start, uint64_t size)
{
    struct process *process = process_current();
    if (start % PAGE_SIZE != 0 || size % PAGE_SIZE != 0 || start > process->memory_end ||
        size > process->memory_end - start || !user_range_valid(start, size, false))
        return -EINVAL;
    vmm_free_with_tables(&process->space, start, size);
    return 0;
}
