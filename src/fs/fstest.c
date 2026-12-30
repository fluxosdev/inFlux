#include "fs/fstest.h"

#include <stddef.h>
#include <stdint.h>

#include "arch/x86_64/timer.h"
#include "fs/vfs.h"
#include "abi/errno.h"
#include "kernel/panic.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/memory.h"
#include "mm/memtest.h"
#include "mm/pmm.h"
#include "proc/thread.h"

#define CHECK(condition) \
    do { \
        if (!(condition)) \
            panic("fstest: failed at %s:%d: %s", __FILE__, __LINE__, #condition); \
    } while (0)

static struct file *open(const char *path, int flags)
{
    struct file *file;
    CHECK(vfs_open(path, flags, &file) == 0);
    return file;
}

static int open_error(const char *path, int flags)
{
    struct file *file;
    int error = vfs_open(path, flags, &file);
    CHECK(error != 0);
    return error;
}

static void write_string(const char *path, int flags, const char *text)
{
    struct file *file = open(path, flags);
    CHECK(vfs_write(file, text, strlen(text)) == (int64_t)strlen(text));
    vfs_close(file);
}

static bool contains(const char *path, const char *text)
{
    char buffer[64];
    struct file *file = open(path, O_RDONLY);
    int64_t count = vfs_read(file, buffer, sizeof(buffer));
    CHECK(count >= 0);
    CHECK(vfs_read(file, buffer, 1) == 0); /* at the end */
    vfs_close(file);
    return (size_t)count == strlen(text) && memcmp(buffer, text, count) == 0;
}

static void test_basics(void)
{
    write_string("/t/a", O_WRONLY | O_CREAT, "hello");
    CHECK(contains("/t/a", "hello"));
    write_string("/t/a", O_WRONLY, "J");
    CHECK(contains("/t/a", "Jello"));
    write_string("/t/a", O_WRONLY | O_APPEND, ", world");
    CHECK(contains("/t/a", "Jello, world"));
    write_string("/t/a", O_WRONLY | O_CREAT | O_TRUNC, "x");
    CHECK(contains("/t/a", "x"));

    /* The same file under different spellings. */
    CHECK(contains("//t///a", "x"));
    CHECK(contains("/t/./../t/a", "x"));
    CHECK(contains("/../../t/a", "x"));
    CHECK(vfs_remove("/t/a") == 0);
    kprintf("fstest: basics ok\n");
}

static void test_errors(void)
{
    static char long_name[NAME_MAX + 5] = "/t/";
    memset(long_name + 3, 'n', NAME_MAX + 1);

    write_string("/t/f", O_WRONLY | O_CREAT, "x");
    CHECK(vfs_mkdir("/t/d") == 0);

    CHECK(open_error("/t/missing", O_RDONLY) == -ENOENT);
    CHECK(open_error("/t/missing/f", O_RDONLY | O_CREAT) == -ENOENT);
    CHECK(open_error("/t/f/x", O_RDONLY) == -ENOTDIR);
    CHECK(open_error("/t/f/", O_RDONLY) == -ENOTDIR);
    CHECK(open_error("/t/new/", O_RDWR | O_CREAT) == -EISDIR);
    CHECK(open_error("/t/d", O_WRONLY) == -EISDIR);
    CHECK(open_error("/", O_RDWR) == -EISDIR);
    CHECK(open_error("t/f", O_RDONLY) == -EINVAL);
    CHECK(open_error("", O_RDONLY) == -EINVAL);
    CHECK(open_error("/t/f", O_ACCMODE) == -EINVAL);
    CHECK(open_error(long_name, O_RDWR | O_CREAT) == -ENAMETOOLONG);

    CHECK(vfs_mkdir("/t/d") == -EEXIST);
    CHECK(vfs_mkdir("/t/f") == -EEXIST);
    CHECK(vfs_mkdir("/") == -EEXIST);
    CHECK(vfs_mkdir("/t/f/d") == -ENOTDIR);
    CHECK(vfs_mkdir("/t/d/e/") == 0);
    CHECK(vfs_remove("/t/d") == -ENOTEMPTY);
    CHECK(vfs_remove("/t/d/e/.") == -EINVAL);
    CHECK(vfs_remove("/t/d/e/") == 0);
    CHECK(vfs_remove("/t/d/e") == -ENOENT);
    CHECK(vfs_remove("/t/f/") == -ENOTDIR);
    CHECK(vfs_remove("/") == -EBUSY);

    char byte;
    struct directory_entry entry;
    struct file *file = open("/t/f", O_RDONLY);
    CHECK(vfs_write(file, "y", 1) == -EBADF);
    CHECK(vfs_read_directory(file, &entry) == -ENOTDIR);
    vfs_close(file);
    file = open("/t/f", O_WRONLY);
    CHECK(vfs_read(file, &byte, 1) == -EBADF);
    vfs_close(file);

    /* A removed directory that is still open must not accept new files. */
    file = open("/t/d", O_RDONLY);
    CHECK(vfs_read(file, &byte, 1) == -EISDIR);
    CHECK(vfs_remove("/t/d") == 0);
    CHECK(vfs_read_directory(file, &entry) == 0);
    struct inode *inode;
    CHECK(file->inode->operations->create(file->inode, "x", INODE_FILE, &inode) == -ENOENT);
    CHECK(file->inode->operations->lookup(file->inode, "..", &inode) == -ENOENT);
    vfs_close(file);

    CHECK(vfs_remove("/t/f") == 0);
    kprintf("fstest: errors ok\n");
}

static uint8_t pattern(size_t i)
{
    return (uint8_t)(i * 7 + i / PAGE_SIZE);
}

/* Whether the memory for files comes back when they are closed. */
static bool in_memory;

static void test_contents(void)
{
    /* Chunks that keep crossing page boundaries at different places. */
    enum { SIZE = 1 << 20, CHUNK = 3001 };
    static uint8_t buffer[CHUNK];

    struct file *file = open("/t/big", O_WRONLY | O_CREAT);
    for (size_t offset = 0; offset < SIZE;) {
        size_t count = SIZE - offset < CHUNK ? SIZE - offset : CHUNK;
        for (size_t i = 0; i < count; i++)
            buffer[i] = pattern(offset + i);
        CHECK(vfs_write(file, buffer, count) == (int64_t)count);
        offset += count;
    }
    vfs_close(file);

    /* Removing it must neither disturb the reader nor free the memory early. */
    file = open("/t/big", O_RDONLY);
    CHECK(vfs_remove("/t/big") == 0);
    CHECK(open_error("/t/big", O_RDONLY) == -ENOENT);
    size_t offset = 0;
    for (int64_t count; (count = vfs_read(file, buffer, CHUNK - 1000)) > 0; offset += count) {
        for (int64_t i = 0; i < count; i++)
            CHECK(buffer[i] == pattern(offset + i));
    }
    CHECK(offset == SIZE);
    size_t before = pmm_free_frames();
    vfs_close(file);
    CHECK(!in_memory || pmm_free_frames() - before == SIZE / PAGE_SIZE);

    /* Truncating a file under a writer leaves a hole, which must read as zeros. */
    memset(buffer, 0xFF, CHUNK);
    file = open("/t/hole", O_WRONLY | O_CREAT);
    for (int i = 0; i < 4; i++)
        CHECK(vfs_write(file, buffer, CHUNK) == CHUNK);
    vfs_close(open("/t/hole", O_WRONLY | O_TRUNC));
    CHECK(vfs_write(file, "end", 3) == 3);
    vfs_close(file);
    file = open("/t/hole", O_RDONLY);
    for (int i = 0; i < 4; i++) {
        CHECK(vfs_read(file, buffer, CHUNK) == CHUNK);
        for (int j = 0; j < CHUNK; j++)
            CHECK(buffer[j] == 0);
    }
    CHECK(vfs_read(file, buffer, CHUNK) == 3 && memcmp(buffer, "end", 3) == 0);
    vfs_close(file);
    CHECK(vfs_remove("/t/hole") == 0);
    kprintf("fstest: contents ok\n");
}

static void test_directories(void)
{
    char path[] = "/t/dir/0";
    CHECK(vfs_mkdir("/t/dir") == 0);
    for (char c = '0'; c <= '9'; c++) {
        path[7] = c;
        write_string(path, O_WRONLY | O_CREAT, "abc");
    }

    /* Remove each entry as it is listed: none may be skipped. */
    struct directory_entry entry;
    struct file *directory = open("/t/dir", O_RDONLY);
    for (char c = '0'; c <= '9'; c++) {
        CHECK(vfs_read_directory(directory, &entry) == 1);
        CHECK(entry.name[0] == c && entry.name[1] == '\0');
        CHECK(entry.type == INODE_FILE && entry.size == 3);
        path[7] = c;
        CHECK(vfs_remove(path) == 0);
    }
    CHECK(vfs_read_directory(directory, &entry) == 0);
    vfs_close(directory);
    CHECK(vfs_remove("/t/dir") == 0);
    kprintf("fstest: directories ok\n");
}

/* Directories that are removed along with their contents. */
static void test_trees(void)
{
    /* No stack is large enough to do this with recursion. On a disk, that would take too long. */
    int depth = in_memory ? 2000 : 200;
    CHECK(vfs_mkdir("/t/tree") == 0);
    for (int i = 0; i < depth; i++) {
        /* Put what there is so far into a new directory, between two files. */
        CHECK(vfs_mkdir("/t/outer") == 0);
        write_string("/t/outer/first", O_WRONLY | O_CREAT, "first");
        CHECK(vfs_rename("/t/tree", "/t/outer/tree") == 0);
        write_string("/t/outer/last", O_WRONLY | O_CREAT, "last");
        CHECK(vfs_rename("/t/outer", "/t/tree") == 0);
    }
    write_string("/t/other", O_WRONLY | O_CREAT, "other");

    struct file *file = open("/t/tree/tree/last", O_RDONLY);
    struct file *directory = open("/t/tree/tree/tree", O_RDONLY);
    CHECK(vfs_remove("/t/tree") == -ENOTEMPTY);
    CHECK(vfs_remove_tree("/t/tree/.") == -EINVAL);
    CHECK(vfs_remove_tree("/") == -EBUSY);
    CHECK(vfs_remove_tree("/t/tree/") == 0);
    CHECK(vfs_remove_tree("/t/tree") == -ENOENT);

    /* Those that are still open can be used as if they had been removed one by one. */
    char buffer[8];
    struct directory_entry entry;
    struct inode *inode;
    CHECK(vfs_read(file, buffer, sizeof(buffer)) == 4 && memcmp(buffer, "last", 4) == 0);
    CHECK(vfs_read_directory(directory, &entry) == 0);
    CHECK(directory->inode->operations->create(directory->inode, "x", INODE_FILE, &inode) ==
          -ENOENT);
    vfs_close(file);
    vfs_close(directory);

    CHECK(contains("/t/other", "other"));
    CHECK(vfs_remove_tree("/t/other/") == -ENOTDIR);
    CHECK(vfs_remove_tree("/t/other") == 0);
    kprintf("fstest: trees ok\n");
}

static void test_full(void)
{
    /* Fill all memory. The error must be clean, and removing the file must undo it. */
    static uint8_t buffer[16 * PAGE_SIZE];
    size_t before = pmm_free_frames();
    struct file *file = open("/t/full", O_WRONLY | O_CREAT);
    int64_t count;
    while ((count = vfs_write(file, buffer, sizeof(buffer))) > 0)
        ;
    CHECK(count == -ENOSPC);
    CHECK(pmm_free_frames() < 16);
    vfs_close(file);
    CHECK(vfs_remove("/t/full") == 0);
    /* The heap keeps what it needed for the frame table. */
    CHECK(pmm_free_frames() >= before - before / 64 - 64);
    kprintf("fstest: full disk ok\n");
}

/* --- Several threads at once ------------------------------------------------ */

#define WORKERS      4
#define WORKER_TICKS 400 /* many time slices, so that threads do interrupt each other */

static struct spinlock done_lock;
static struct wait_queue done_queue;
static int workers_running;
static uint64_t deadline;

static void worker_done(void)
{
    uint64_t flags = spin_lock(&done_lock);
    workers_running--;
    spin_unlock(&done_lock, flags);
    wait_queue_wake_all(&done_queue);
}

static void run_workers(void (*entry)(void *))
{
    deadline = timer_ticks() + WORKER_TICKS;
    workers_running = WORKERS;
    for (uint64_t i = 0; i < WORKERS; i++)
        CHECK(thread_create("fs worker", entry, (void *)i));

    uint64_t flags = spin_lock(&done_lock);
    while (workers_running > 0)
        wait_queue_sleep(&done_queue, &done_lock);
    spin_unlock(&done_lock, flags);
}

/* Create and remove files in one directory, both under a name of our own and under one
 * that all workers fight over. */
static void directory_worker(void *argument)
{
    char own_path[] = "/t/w/own0";
    own_path[8] += (char)(uint64_t)argument;

    while (timer_ticks() < deadline) {
        write_string(own_path, O_WRONLY | O_CREAT, "own");
        CHECK(contains(own_path, "own"));
        CHECK(vfs_remove(own_path) == 0);

        struct file *shared = open("/t/w/shared", O_WRONLY | O_CREAT | O_TRUNC);
        CHECK(vfs_write(shared, own_path, sizeof(own_path)) == sizeof(own_path));
        int error = vfs_remove("/t/w/shared");
        CHECK(error == 0 || error == -ENOENT);
        vfs_close(shared);
    }
    worker_done();
}

static void test_shared_directory(void)
{
    CHECK(vfs_mkdir("/t/w") == 0);
    run_workers(directory_worker);
    CHECK(vfs_remove("/t/w") == 0); /* fails if a file was left behind */
    kprintf("fstest: shared directory ok\n");
}

/* All workers fill the same tree, each a directory of its own, and all remove all of it. */
static void tree_worker(void *argument)
{
    char path[] = "/t/w/tree/own0/file";
    char *slash = &path[14];
    slash[-1] += (char)(uint64_t)argument;

    while (timer_ticks() < deadline) {
        int error = vfs_mkdir("/t/w/tree");
        CHECK(error == 0 || error == -EEXIST);
        thread_yield();
        *slash = '\0';
        error = vfs_mkdir(path);
        CHECK(error == 0 || error == -ENOENT);
        *slash = '/';
        thread_yield();
        struct file *file;
        int open_error = vfs_open(path, O_WRONLY | O_CREAT, &file);
        CHECK(open_error == 0 || open_error == -ENOENT);
        thread_yield();
        error = vfs_remove_tree("/t/w/tree");
        CHECK(error == 0 || error == -ENOENT);
        if (!open_error) {
            CHECK(vfs_write(file, path, sizeof(path)) == sizeof(path));
            vfs_close(file);
        }
    }
    worker_done();
}

static void test_shared_tree(void)
{
    CHECK(vfs_mkdir("/t/w") == 0);
    run_workers(tree_worker);
    CHECK(vfs_remove_tree("/t/w") == 0); /* one can have started a new tree at the end */
    kprintf("fstest: shared tree ok\n");
}

/* Append small records to one file. They are tiny so that most of the time goes into
 * finding the end of the file, and an odd size so that some straddle two pages. */
#define RECORD_SIZE 3
#define MAX_RECORDS ((4 << 20) / RECORD_SIZE) /* per worker, to bound the memory used */

static uint64_t records[WORKERS];

static void append_worker(void *argument)
{
    uint64_t index = (uint64_t)argument, count = 0;
    uint8_t record[RECORD_SIZE];
    memset(record, (int)index, sizeof(record));

    struct file *log = open("/t/log", O_WRONLY | O_APPEND);
    for (; count < MAX_RECORDS && timer_ticks() < deadline; count++)
        CHECK(vfs_write(log, record, sizeof(record)) == sizeof(record));
    vfs_close(log);
    records[index] = count;
    worker_done();
}

static void test_shared_append(void)
{
    write_string("/t/log", O_WRONLY | O_CREAT, "");
    run_workers(append_worker);

    /* Every record must be there, in one piece. */
    uint8_t buffer[1000 * RECORD_SIZE];
    uint64_t total = 0;
    struct file *log = open("/t/log", O_RDONLY);
    for (int64_t count; (count = vfs_read(log, buffer, sizeof(buffer))) > 0;) {
        CHECK(count % RECORD_SIZE == 0);
        for (int64_t i = 0; i < count; i += RECORD_SIZE) {
            CHECK(buffer[i] < WORKERS && records[buffer[i]] > 0);
            CHECK(buffer[i + 1] == buffer[i] && buffer[i + 2] == buffer[i]);
            records[buffer[i]]--;
            total++;
        }
    }
    vfs_close(log);
    for (int i = 0; i < WORKERS; i++)
        CHECK(records[i] == 0);
    CHECK(vfs_remove("/t/log") == 0);
    kprintf("fstest: shared append ok, %lu records\n", total);
}

void fstest_run_general(void)
{
    test_basics();
    test_errors();
    test_contents();
    test_directories();
    test_trees();
    test_shared_directory();
    test_shared_tree();
    test_shared_append();
}

void fstest_run(const char *cmdline)
{
    if (strcmp(cmdline, "test=fs") != 0)
        return;

    unsigned threads = thread_count();
    size_t frames = 0, bytes = 0;
    in_memory = true;
    /* The first round can leave something behind for the others to use; after that, nothing may
     * be lost. */
    for (int round = 0; round < 2; round++) {
        CHECK(vfs_mkdir("/t") == 0);
        fstest_run_general();
        test_full();
        CHECK(vfs_remove("/t") == 0);
        while (thread_count() > threads)
            thread_sleep(1);
        if (round == 0) {
            frames = memtest_count_frames();
            bytes = heap_check();
        }
    }
    CHECK(heap_check() == bytes);
    CHECK(memtest_count_frames() == frames);
    kprintf("fstest: all passed\n");
}
