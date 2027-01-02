#include <abi/gpu.h>
#include <display.h>
#include <http.h>
#include <network.h>
#include <sound.h>

#include "../tls/certificate.h"

/*
 * The user space self-test, started by the kernel for `test=user`. It runs itself again,
 * with a mode as its first argument, whenever it needs another process. Exits with 0 if
 * everything works.
 */

#define SELF "/bin/usertest"

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            printf("usertest: failed at %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            exit(1); \
        } \
    } while (0)

/* usertest.asm */
bool registers_survive(uint64_t seed, uint64_t iterations);
bool flags_survive(uint64_t iterations);
bool fpu_survives(uint64_t seed, uint64_t iterations);
bool fpu_is_clear(void);
void use_privileged_instruction(void);
void use_io_port(void);
void fail_in_x87(void);
unsigned fail_in_sse(void);
void use_avx(void);
void return_to_non_canonical(void);
void use_bad_stack(void);
void use_trap_flag(void);

/* start.asm */
int64_t system_call(uint64_t number, uint64_t a, uint64_t b, uint64_t c, uint64_t d);
int64_t system_call_5(uint64_t number, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e);

/* Room for whichever test is running. There is only one such area because many of us have to fit
 * into memory at the same time. */
static uint8_t scratch[256 * 1024] __attribute__((aligned(16)));

#define KERNEL_ADDRESS ((void *)0xffffffff80000000)
#define UNMAPPED       ((void *)0x10000000)

static int start_with(const char *mode, const char *argument, int input, int output, int group)
{
    char *const argv[] = { "usertest", (char *)mode, (char *)argument, NULL };
    const int fds[3] = { input, output, STDERR };
    int pid = spawn_in_group(SELF, argv, fds, group);
    CHECK(pid > 0);
    return pid;
}

static int start(const char *mode, const char *argument)
{
    return start_with(mode, argument, STDIN, STDOUT, GROUP_INHERIT);
}

static int start_in_group(const char *mode, const char *argument, int group)
{
    return start_with(mode, argument, STDIN, STDOUT, group);
}

static int finish(int pid)
{
    int status = -1;
    CHECK(wait(pid, &status) == pid);
    return status;
}

/* --- Arguments ----------------------------------------------------------- */

static int check_arguments(int argc, char **argv)
{
    return argc == 5 && strcmp(argv[0], "") == 0 && strcmp(argv[2], "two words") == 0 &&
                   strcmp(argv[3], "") == 0 && strcmp(argv[4], "last") == 0 && !argv[5] &&
                   (uint64_t)argv % 16 == 8
               ? 42 : 1;
}

/* As many arguments as possible, which together also are as long as possible. */
#define FULL_ARGUMENT_SIZE (MAX_ARGUMENT_BYTES / MAX_ARGUMENTS)

static void make_full_argument(char text[FULL_ARGUMENT_SIZE], int number)
{
    snprintf(text, FULL_ARGUMENT_SIZE, "%0*d", FULL_ARGUMENT_SIZE - 1, number);
}

static int check_full_arguments(int argc, char **argv)
{
    /* They must not take away from the stack. */
    volatile uint8_t room[60 * 1024];
    room[0] = 42;
    char expected[FULL_ARGUMENT_SIZE];
    for (int i = 2; i < argc; i++) {
        make_full_argument(expected, i);
        if (strcmp(argv[i], expected) != 0)
            return 1;
    }
    return argc == MAX_ARGUMENTS && !argv[argc] ? room[0] : 1;
}

static void test_arguments(void)
{
    char *const argv[] = { "", "arguments", "two words", "", "last", NULL };
    CHECK(finish(spawn(SELF, argv, NULL)) == 42);

    char **many = (char **)scratch;
    char *strings = (char *)scratch + (MAX_ARGUMENTS + 2) * sizeof(many[0]);
    for (int i = 0; i < MAX_ARGUMENTS; i++) {
        many[i] = strings + i * FULL_ARGUMENT_SIZE;
        make_full_argument(many[i], i);
    }
    many[MAX_ARGUMENTS] = NULL;
    many[1] = "full-arguments!"; /* just as long */
    CHECK(strlen(many[1]) == FULL_ARGUMENT_SIZE - 1);
    CHECK(finish(spawn(SELF, many, NULL)) == 42);
    many[1] = "full-arguments!!";
    CHECK(spawn(SELF, many, NULL) == -E2BIG);

    for (int i = 0; i <= MAX_ARGUMENTS; i++)
        many[i] = "x";
    many[MAX_ARGUMENTS + 1] = NULL;
    CHECK(spawn(SELF, many, NULL) == -E2BIG);

    char *long_argument = (char *)scratch;
    memset(long_argument, 'x', MAX_ARGUMENT_BYTES);
    long_argument[MAX_ARGUMENT_BYTES] = '\0';
    char *const too_long[] = { long_argument, NULL };
    CHECK(spawn(SELF, too_long, NULL) == -E2BIG);

    char *const none[] = { NULL };
    CHECK(finish(spawn("/bin/hello", none, NULL)) == 0);
    printf("usertest: arguments ok\n");
}

/* --- Bad addresses given to the kernel ----------------------------------- */

static char page[2 * 4096] __attribute__((aligned(4096)));

static void test_pointers(void)
{
    /* The last byte of the program's memory, so that a range starting there runs out of it. */
    char *end = page;
    while (write(STDOUT, end + 4095, 0) == 0 && open(end + 4096, O_RDONLY) != -EFAULT)
        end += 4096;
    end += 4095;

    int fd = open("/pointers", O_RDWR | O_CREAT);
    CHECK(fd >= 0);
    void *const bad[] = { NULL, (void *)8, UNMAPPED, KERNEL_ADDRESS,
                          (void *)0xffff800000000000, (void *)0x8000000000000000,
                          (void *)0x7ffffffff000, (void *)-1, end };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK(write(fd, bad[i], 2) == -EFAULT);
        CHECK(write(fd, bad[i], SIZE_MAX) == -EFAULT);
        CHECK(read(fd, bad[i], 2) == -EFAULT);
        CHECK(wait(-1, bad[i]) == -EFAULT || !bad[i]);
        CHECK(getcwd(bad[i], 100) == -EFAULT || bad[i] == end);
        CHECK(spawn(SELF, bad[i], NULL) == -EFAULT);
        char *const argv[] = { "usertest", bad[i], NULL };
        CHECK(!bad[i] || bad[i] == end || spawn(SELF, argv, NULL) == -EFAULT);
        CHECK(!bad[i] || spawn(SELF, argv, bad[i]) == -EFAULT);
        if (bad[i] != end) {
            CHECK(open(bad[i], O_RDONLY) == -EFAULT);
            CHECK(chdir(bad[i]) == -EFAULT);
            CHECK(mount(bad[i], "/", 0) == -EFAULT && mount("none", bad[i], 0) == -EFAULT);
            CHECK(format_disk(bad[i], "", 0) == -EFAULT);
            CHECK(format_disk("none", bad[i], 0) == -EFAULT);
            CHECK(create_partition(bad[i], 1 << 20, 1 << 20, 0) == -EFAULT);
            CHECK(delete_partition(bad[i]) == -EFAULT);
            CHECK(write_boot_code(bad[i], page, 1000) == -EFAULT);
            CHECK(write_boot_code("none", bad[i], 1000) == -EFAULT);
        }
    }
    CHECK(read(fd, page, 10) == 0); /* nothing was written */

    /* Reading into code or constants would bypass their protection. */
    CHECK(write(fd, "abc", 3) == 3);
    close(fd);
    fd = open("/pointers", O_RDONLY);
    CHECK(read(fd, (void *)(uint64_t)test_pointers, 3) == -EFAULT);
    CHECK(read(fd, (void *)(uint64_t)SELF, 3) == -EFAULT);
    CHECK(read(fd, page + 4095, 3) == 3); /* across two pages is fine */
    CHECK(page[4095] == 'a' && page[4096] == 'b' && page[4097] == 'c');
    close(fd);
    CHECK(remove("/pointers") == 0);

    CHECK(system_call(1000, 0, 0, 0, 0) == -ENOSYS);
    CHECK(system_call(UINT64_MAX, 0, 0, 0, 0) == -ENOSYS);
    printf("usertest: pointers ok\n");
}

/* --- Programs that misbehave --------------------------------------------- */

static int recurse(volatile int *depth)
{
    volatile int next = *depth + 1;
    return next ? recurse(&next) + next : 0;
}

/* Use memory that has been given back. */
static int use_shrunk_memory(void)
{
    int64_t start = system_call(SYS_GROW, 4096, 0, 0, 0);
    *(volatile char *)start = 1;
    CHECK(system_call(SYS_SHRINK, (uint64_t)start, 4096, 0, 0) == 0);
    return *(volatile char *)start;
}

/* With software emulation, QEMU can set the divide-by-zero flag even though
 * the exception is unmasked, and return instead of delivering #XM. */
#define SSE_FLAG_ONLY 77

static bool running_on_tcg(void)
{
    unsigned leaf, vendor[3];
    __asm__ volatile("cpuid" : "=a"(leaf), "=b"(vendor[0]), "=c"(vendor[1]), "=d"(vendor[2])
                     : "a"(0x40000000));
    return memcmp(vendor, "TCGTCGTCGTCG", sizeof(vendor)) == 0;
}

static int misbehave(const char *how)
{
    static uint8_t data_code[] = { 0xC3 }; /* ret */
    volatile uint8_t stack_code[] = { 0xC3 };
    volatile int zero = 0;

    switch (how[0]) {
    case 'a': return *(volatile int *)NULL;
    case 'b': return *(volatile int *)KERNEL_ADDRESS;
    case 'c': *(volatile int *)KERNEL_ADDRESS = 0; break;
    case 'd': *(volatile char *)(uint64_t)exit = 0; break;      /* code */
    case 'e': *(volatile char *)(uint64_t)SELF = 0; break;      /* constant */
    case 'f': ((void (*)(void))(uint64_t)data_code)(); break;
    case 'g': ((void (*)(void))(uint64_t)stack_code)(); break;
    case 'h': ((void (*)(void))KERNEL_ADDRESS)(); break;
    case 'i': return recurse(&zero);
    case 'j': return (zero + 100) / zero; /* 1 / zero needs no division instruction */
    case 'k': __builtin_trap();
    case 'l': use_privileged_instruction(); break;
    case 'm': use_io_port(); break;
    case 'n': return_to_non_canonical(); break;
    case 'o': fail_in_x87(); break;
    case 'p': return fail_in_sse() == 0x1D84 && running_on_tcg() ? SSE_FLAG_ONLY : 0;
    case 'q': use_bad_stack(); break;
    case 'r': use_trap_flag(); break;
    case 's': return *(volatile int *)0x7ffffffff000; /* just past the stack */
    case 't': __asm__ volatile("int $32"); break;     /* pretend to be the timer */
    case 'u': return use_shrunk_memory();
    case 'v': use_avx(); break;
    }
    return 0;
}

static void test_faults(void)
{
    enum { DE = 0, DB = 1, UD = 6, GP = 13, PF = 14, MF = 16, XM = 19 };
    static const uint8_t expected[] = {
        PF, PF, PF, PF, PF, PF, PF, PF, PF, DE, UD, GP, GP, GP, MF, XM, PF, DB, PF, GP, PF, UD,
    };
    for (size_t i = 0; i < sizeof(expected); i++) {
        char how[] = { (char)('a' + i), '\0' };
        int status = finish(start("misbehave", how));
        if (expected[i] == XM && status == SSE_FLAG_ONLY) {
            printf("usertest: QEMU TCG set the SSE divide-by-zero flag, #XM delivery untested\n");
            continue;
        }
        if (status != (STATUS_FAULT | expected[i])) {
            printf("usertest: misbehaving in way '%s' gave status %#x\n", how, status);
            exit(1);
        }
    }
    printf("usertest: faults ok\n");
}

/* --- Isolation and preemption -------------------------------------------- */

static volatile uint64_t private_value; /* at the same address in every process */
static volatile char zeros[16 * 4096];

static int check_isolation(const char *argument)
{
    /* Memory starts out clear, whatever others left in it. */
    for (size_t i = 0; i < sizeof(zeros); i++) {
        if (zeros[i])
            return 3;
        zeros[i] = argument[0];
    }

    uint64_t own = (uint64_t)argument[0];
    private_value = own;
    uint64_t end = uptime() + 300;
    while (uptime() < end) {
        for (int i = 0; i < 1000; i++) {
            if (private_value != own)
                return 1;
        }
    }
    if (!registers_survive(own * 0x0101010101010101ul, 2000000))
        return 2;
    if (!fpu_survives(own % 4, 2000000))
        return 5;
    return flags_survive(2000000) ? 0 : 4;
}

static void test_isolation(void)
{
    int pids[4];
    for (int i = 0; i < 4; i++) {
        char argument[] = { (char)('A' + i), '\0' };
        pids[i] = start("isolation", argument);
    }
    /* None of them gives up the CPU, but sleeping must work regardless. */
    uint64_t before = uptime();
    sleep(20);
    uint64_t elapsed = uptime() - before;
    CHECK(elapsed >= 20 && elapsed < 200);

    /* Keep the kernel busy with copying in the meantime. */
    static char written[3 * 4096], found[sizeof(written)];
    int fd = open("/busy", O_RDWR | O_CREAT);
    CHECK(fd >= 0);
    for (int round = 0; uptime() < before + 800; round++) {
        memset(written, round, sizeof(written));
        CHECK(write_all(fd, written, sizeof(written)) == 0);
        int reader = open("/busy", O_RDONLY);
        CHECK(read(reader, found, sizeof(found)) == sizeof(found));
        CHECK(memcmp(written, found, sizeof(found)) == 0);
        CHECK(close(reader) == 0 && close(fd) == 0);
        fd = open("/busy", O_RDWR | O_TRUNC);
        CHECK(fd >= 0);
    }
    CHECK(close(fd) == 0 && remove("/busy") == 0);
    CHECK(finish(start("clear-fpu", NULL)) == 0);
    for (int i = 0; i < 4; i++)
        CHECK(finish(pids[i]) == 0);
    printf("usertest: isolation ok\n");
}

static int keep_flags_set(void)
{
    for (uint64_t end = uptime() + 300; uptime() < end;) {
        if (!flags_survive(100000))
            return 1;
    }
    return 0;
}

/* When the last child exits, the timer switches from the one that has flags set straight to
 * our system call, which then copies the status. The flags must not get in its way. */
static void test_flags(void)
{
    int pid = start("flags", NULL);
    for (int i = 0; i < 8; i++)
        CHECK(finish(start("exit-after", "5")) == 5);
    CHECK(finish(pid) == 0);
    printf("usertest: flags ok\n");
}

/* --- Files --------------------------------------------------------------- */

static bool file_contains(const char *path, const char *text)
{
    char buffer[1024];
    int fd = open(path, O_RDONLY);
    CHECK(fd >= 0);
    int64_t count = read(fd, buffer, sizeof(buffer));
    close(fd);
    return count == (int64_t)strlen(text) && memcmp(buffer, text, strlen(text)) == 0;
}

static bool working_directory_is(const char *path)
{
    char buffer[PATH_MAX];
    return getcwd(buffer, sizeof(buffer)) == (int)strlen(path) && strcmp(buffer, path) == 0;
}

static void test_files(void)
{
    CHECK(working_directory_is("/"));
    CHECK(mkdir("/u") == 0 && mkdir("u/v") == 0);
    CHECK(chdir("u//./v/") == 0 && working_directory_is("/u/v"));
    CHECK(chdir("..") == 0 && working_directory_is("/u"));
    CHECK(chdir("missing") == -ENOENT && chdir("missing/..") == -ENOENT);
    CHECK(chdir("") == -ENOENT && working_directory_is("/u"));
    char tiny[2];
    CHECK(getcwd(tiny, sizeof(tiny)) == -ENAMETOOLONG);

    /* Redirect the output of a program, which also inherits the working directory. */
    int fd = open("out", O_WRONLY | O_CREAT);
    CHECK(fd >= 0 && chdir("out") == -ENOTDIR);
    char *const argv[] = { "usertest", "print", "redirected", NULL };
    int fds[3] = { STDIN, fd, STDERR };
    CHECK(finish(spawn("../bin/usertest", argv, fds)) == 0);
    CHECK(write(fd, "!", 1) == 1); /* the offset is shared */
    close(fd);
    CHECK(file_contains("/u/out", "redirected in /u!"));
    fds[1] = fd;
    CHECK(spawn(SELF, argv, fds) == -EBADF);
    fds[1] = -1;
    CHECK(spawn(SELF, argv, fds) == -EBADF);

    struct directory_entry entry;
    fd = open(".", O_RDONLY);
    CHECK(read_directory(fd, &entry) == 1 && strcmp(entry.name, "v") == 0);
    CHECK(entry.type == INODE_DIRECTORY);
    CHECK(read_directory(fd, &entry) == 1 && strcmp(entry.name, "out") == 0);
    CHECK(entry.type == INODE_FILE && entry.size == 17);
    CHECK(read_directory(fd, &entry) == 0);
    close(fd);

    CHECK(close(fd) == -EBADF && close(-1) == -EBADF && close(1 << 20) == -EBADF);
    CHECK(read(99, tiny, 1) == -EBADF && write(-1, tiny, 1) == -EBADF);

    /* Use up all descriptors. */
    int opened = 0;
    while ((fd = open("out", O_RDONLY)) >= 0)
        opened++;
    CHECK(fd == -EMFILE && opened == 61);
    for (fd = 3; fd < 3 + opened; fd++)
        CHECK(close(fd) == 0);

    /* A single transfer is limited, but nothing gets lost. */
    uint8_t *large = scratch;
    const size_t large_size = 3 * MAX_TRANSFER / 2;
    memset(large, 'L', large_size);
    fd = open("large", O_WRONLY | O_CREAT);
    CHECK(write(fd, large, large_size) == MAX_TRANSFER);
    CHECK(write_all(fd, large, large_size - MAX_TRANSFER) == 0);
    close(fd);
    memset(large, 0, large_size);
    fd = open("large", O_RDONLY);
    CHECK(read(fd, large, large_size) == MAX_TRANSFER);
    CHECK(read(fd, large, large_size) == (int64_t)(large_size - MAX_TRANSFER));
    CHECK(large[0] == 'L' && read(fd, large, 1) == 0);
    close(fd);

    CHECK(remove("large") == 0 && remove("out") == 0 && remove("v") == 0);
    CHECK(chdir("/") == 0 && remove("u") == 0);
    printf("usertest: files ok\n");
}

/* --- Files that are not programs ----------------------------------------- */

static int spawn_bytes(const void *bytes, size_t size)
{
    int fd = open("/program", O_WRONLY | O_CREAT | O_TRUNC);
    CHECK(fd >= 0 && write_all(fd, bytes, size) == 0);
    close(fd);
    char *const argv[] = { "program", NULL };
    return spawn("/program", argv, NULL);
}

static void test_bad_programs(void)
{
    char *const argv[] = { "x", NULL };
    CHECK(spawn("/missing", argv, NULL) == -ENOENT);
    CHECK(spawn("/bin", argv, NULL) == -EISDIR);
    CHECK(spawn("/etc/motd", argv, NULL) == -ENOEXEC);
    CHECK(spawn_bytes("", 0) == -ENOEXEC);

    uint8_t *program = scratch;
    int fd = open("/bin/hello", O_RDONLY);
    size_t size = 0;
    for (int64_t count; (count = read(fd, program + size, sizeof(scratch) - size)) > 0;)
        size += (size_t)count;
    close(fd);
    CHECK(size > 200 && size < sizeof(scratch));

    CHECK(finish(spawn_bytes(program, size)) == 1); /* argc */
    CHECK(spawn_bytes(program, 63) == -ENOEXEC);
    CHECK(spawn_bytes(program, 100) == -ENOEXEC);
    CHECK(spawn_bytes(program, 5000) == -ENOEXEC);

    /* Damage the header of the first segment, at offset 64 in the file. */
    uint64_t *address = (uint64_t *)(program + 64 + 16);
    uint64_t *file_size = (uint64_t *)(program + 64 + 32);
    uint64_t *memory_size = (uint64_t *)(program + 64 + 40);
    static const uint64_t bad_addresses[] = {
        0, 0xffffffff80000000, 0xffff800000000000, 0x7fffffffe000, 0x7ffffffee000,
        0x800000000000, 0xfffffffffffff000, 0x401000, /* the next segment */
    };
    uint64_t good = *address;
    for (size_t i = 0; i < sizeof(bad_addresses) / sizeof(bad_addresses[0]); i++) {
        *address = bad_addresses[i];
        CHECK(spawn_bytes(program, size) == -ENOEXEC);
    }
    *address = good;
    good = *memory_size;
    *memory_size = UINT64_MAX;
    CHECK(spawn_bytes(program, size) == -ENOEXEC);
    *memory_size = 1ul << 46; /* fits the address space, but not into memory */
    CHECK(spawn_bytes(program, size) == -ENOMEM);
    *memory_size = *file_size - 1;
    CHECK(spawn_bytes(program, size) == -ENOEXEC);
    *memory_size = good;

    uint64_t *entry = (uint64_t *)(program + 24);
    good = *entry;
    *entry = 0x8000000000000000;
    CHECK(spawn_bytes(program, size) == -ENOEXEC);
    *entry = 0x7fffffffeffe; /* allowed, but there is no code there */
    CHECK(finish(spawn_bytes(program, size)) == (STATUS_FAULT | 14));
    *entry = good;
    CHECK(remove("/program") == 0);
    printf("usertest: bad programs ok\n");
}

/* --- Families ------------------------------------------------------------ */

static void test_wait(void)
{
    int status;
    CHECK(wait(-1, &status) == -ECHILD);
    CHECK(wait(getpid(), &status) == -ECHILD && wait(1 << 20, &status) == -ECHILD);

    /* Out of order: the second one has long exited by the time it is asked for. */
    int slow = start("exit-after", "40"), fast = start("exit-after", "0");
    CHECK(finish(slow) == 40);
    CHECK(wait(slow, &status) == -ECHILD);
    CHECK(wait(-1, &status) == fast && status == 0);
    CHECK(wait(-1, NULL) == -ECHILD);

    /* Children whose parent exits first, before and after they do. */
    CHECK(finish(start("orphans", NULL)) == 7);
    sleep(100);
    CHECK(wait(-1, NULL) == -ECHILD); /* they are not ours */

    /* Many at once. */
    int count = 0;
    char *const argv[] = { "usertest", "exit-after", "1", NULL };
    while (count < 100 && spawn(SELF, argv, NULL) > 0)
        count++;
    CHECK(count == 100);
    while (wait(-1, &status) > 0) {
        CHECK(status == 1);
        count--;
    }
    CHECK(count == 0);
    printf("usertest: wait ok\n");
}

/* --- Moving files -------------------------------------------------------- */

static enum inode_type type_of(const char *path)
{
    struct file_status status;
    CHECK(stat(path, &status) == 0);
    return status.type;
}

static void create(const char *path, const char *contents)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC);
    CHECK(fd >= 0 && write_all(fd, contents, strlen(contents)) == 0 && close(fd) == 0);
}

/* The version of a file tells whether to look at it again. */
static void test_versions(void)
{
    struct file_status before, after;
    create("/v", "one");
    CHECK(stat("/v", &before) == 0 && file_contains("/v", "one"));
    CHECK(stat("/v", &after) == 0 && after.version == before.version);
    int fd = open("/v", O_WRONLY); /* neither the size nor the id changes */
    CHECK(fd >= 0 && write_all(fd, "two", 3) == 0 && close(fd) == 0);
    CHECK(stat("/v", &after) == 0 && after.id == before.id && after.size == before.size);
    CHECK(after.version != before.version);
    fd = open("/v", O_WRONLY | O_TRUNC);
    CHECK(fd >= 0 && close(fd) == 0);
    CHECK(stat("/v", &before) == 0 && before.version != after.version);
    CHECK(remove("/v") == 0);
    printf("usertest: versions ok\n");
}

static void test_rename(void)
{
    CHECK(mkdir("/r") == 0 && chdir("/r") == 0 && mkdir("d") == 0 && mkdir("d/e") == 0);
    create("a", "aaa");
    create("b", "b");

    struct file_status a, b;
    CHECK(stat("a", &a) == 0 && a.type == INODE_FILE && a.size == 3);
    CHECK(stat("/r/./a", &b) == 0 && a.id == b.id);
    CHECK(stat("b", &b) == 0 && a.id != b.id);
    CHECK(stat("a/", &b) == -ENOTDIR && stat("c", &b) == -ENOENT);
    CHECK(type_of("/") == INODE_DIRECTORY && type_of("d/") == INODE_DIRECTORY);

    CHECK(rename("a", "c") == 0 && stat("a", &b) == -ENOENT);
    CHECK(stat("c", &b) == 0 && b.id == a.id);
    int fd = open("b", O_RDONLY);
    CHECK(rename("c", "b") == 0 && file_contains("b", "aaa")); /* replaces it */
    char old;
    CHECK(read(fd, &old, 1) == 1 && old == 'b' && close(fd) == 0); /* still there if open */
    CHECK(rename("b", "d/e/b") == 0 && file_contains("/r/d/e/b", "aaa"));
    CHECK(rename("d/e/b", "d/e/b") == 0 && file_contains("/r/d/e/b", "aaa"));

    CHECK(rename("d", "d/e/f") == -EINVAL && rename("d", "d/f") == -EINVAL);
    CHECK(mkdir("x") == 0 && rename("d", "x") == 0 && rename("x", "x/e") == -EINVAL);
    CHECK(mkdir("y") == 0 && rename("y", "x") == -ENOTEMPTY && rename("y", "x/y") == 0);
    CHECK(rename("x/e/b", "x/y") == -EISDIR && rename("x/y", "x/e/b") == -ENOTDIR);
    CHECK(rename("x/e/b", "z/") == -ENOTDIR && rename("x/e/b/", "z") == -ENOTDIR);
    CHECK(rename("none", "z") == -ENOENT && rename("x", "none/z") == -ENOENT);
    CHECK(rename("x/.", "z") == -EBUSY && rename("x", "x/..") == -EBUSY);
    CHECK(rename("/", "/z") == -EBUSY);

    /* A directory moves along with what is in it, and "..", which processes may be using. */
    CHECK(chdir("x/e") == 0 && rename("/r/x/e", "/r/e") == 0);
    CHECK(stat("b", &b) == -ENOENT); /* the working directory is a path */
    CHECK(chdir("/r/e/..") == 0 && working_directory_is("/r") && file_contains("e/b", "aaa"));

    CHECK(remove("e/b") == 0 && remove("e") == 0 && remove("x/y") == 0 && remove("x") == 0);
    CHECK(chdir("/") == 0 && remove("/r") == 0);
    printf("usertest: rename ok\n");
}

/* --- Killing ------------------------------------------------------------- */

static volatile bool never;

/* Do various things until killed. */
static int be_busy(const char *how)
{
    char buffer[16];
    while (!never) {
        switch (how[0]) {
        case 's': sleep(1000000); break;
        case 'y': yield(); break;
        case 'r': read(STDIN, buffer, sizeof(buffer)); break;
        case 'w': finish(start("busy", "sleep")); break;
        case 'm':
            create("/busy", "contents");
            finish(start("exit-after", "0"));
            break;
        }
    }
    return 0;
}

/* Wait until nothing is left of a group. Its processes die independently of each other. */
static void await_end(int group)
{
    for (int i = 0; kill(group) == 0; i++) {
        CHECK(i < 1000);
        sleep(1);
    }
}

/* Start programs until killed. Time slices take 10 ms, so ours ends amid that, and then it is the
 * turn of the one that kills us. */
static int start_many(void)
{
    sleep(1); /* what follows begins with a new time slice */
    for (uint64_t end = uptime() + 8; uptime() < end;)
        ;
    for (int i = 0; i < 30; i++)
        start("print-late", NULL);
    sleep(1000000);
    return 0;
}

/* A program that is just being started belongs to the group as well. */
static void test_kill_while_starting(void)
{
    for (int i = 0; i < 10; i++) {
        int fds[2];
        char byte;
        CHECK(pipe(fds) == 0);
        int pid = start_with("start-many", NULL, STDIN, fds[1], GROUP_NEW);
        CHECK(close(fds[1]) == 0);
        sleep(5);
        CHECK(kill(pid) == 0 && finish(pid) == STATUS_KILLED);
        CHECK(read(fds[0], &byte, 1) == 0); /* nobody is left who could write */
        CHECK(close(fds[0]) == 0);
    }
}

static void test_kill(void)
{
    static const char *const activities[] = { "loop", "sleep", "yield", "read", "wait", "mix" };
    for (int i = 0; i < 6; i++) {
        int pid = start_in_group("busy", activities[i], GROUP_NEW);
        sleep(30);
        uint64_t before = uptime();
        CHECK(kill(pid) == 0 && finish(pid) == STATUS_KILLED);
        CHECK(uptime() - before < 1000);
        await_end(pid);
    }

    /* One that waits for input, unlike the one above, which is not in the foreground. */
    int first = start_in_group("busy", "read", GROUP_FOREGROUND);
    sleep(30);
    CHECK(kill(first) == 0 && finish(first) == STATUS_KILLED);
    CHECK(console_foreground(STDIN, 0, CONSOLE_LINE_MODE) == 0);

    /* At all kinds of moments, including before it runs at all. */
    for (uint64_t i = 0; i < 40; i++) {
        int pid = start_in_group("busy", i % 2 ? "mix" : "wait", GROUP_NEW);
        if (i % 4)
            sleep(i / 4);
        CHECK(kill(pid) == 0 && finish(pid) == STATUS_KILLED);
        await_end(pid);
    }
    int error = remove("/busy");
    CHECK(error == 0 || error == -ENOENT);
    test_kill_while_starting();

    CHECK(kill(first) == -ESRCH && kill(0) == -ESRCH && kill(-1) == -ESRCH);
    CHECK(kill(1) == -ESRCH); /* what the kernel started is exempt, and that can be us */
    printf("usertest: kill ok\n");
}

/* --- Working directories in use ------------------------------------------ */

/* Find a disc that is not mounted, which normally is the one that the system started from. */
static bool find_disc(struct disk_info *disk)
{
    for (unsigned i = 0; disk_info(i, disk) == 1; i++) {
        if (disk->type == DISK_OPTICAL && disk->size > 0 && !disk->path[0])
            return true;
    }
    return false;
}

static void test_directory_in_use(void)
{
    /* One that is gone is of little use, but does not keep us from starting programs. */
    CHECK(mkdir("/gone") == 0 && chdir("/gone") == 0 && remove("/gone") == 0);
    CHECK(open("file", O_WRONLY | O_CREAT) == -ENOENT);
    CHECK(finish(start("exit-after", "0")) == 0 && chdir("..") == -ENOENT && chdir("/") == 0);

    static struct disk_info disk;
    if (!find_disc(&disk)) {
        printf("usertest: directories in use skipped, as there is no disc\n");
        return;
    }
    CHECK(mkdir("/disc") == 0 && mount(disk.name, "/disc", 0) == 0);
    CHECK(chdir("/disc") == 0 && unmount("/disc") == -EBUSY && unmount(".") == -EBUSY);
    CHECK(chdir("boot") == 0 && unmount("/disc") == -EBUSY);
    CHECK(chdir("missing") == -ENOENT && unmount("/disc") == -EBUSY);

    /* Another process that has inherited it keeps it in use until it exits. */
    int pid = start_in_group("exit-after", "60000", GROUP_NEW);
    CHECK(chdir("/") == 0 && unmount("/disc") == -EBUSY);
    CHECK(kill(pid) == 0 && finish(pid) == STATUS_KILLED);
    CHECK(unmount("/disc") == 0 && chdir("/disc/boot") == -ENOENT && remove("/disc") == 0);
    printf("usertest: directories in use ok\n");
}

/* --- Process groups ------------------------------------------------------ */

/* Find a process among all of them, which have to be in the order of their ids. */
static bool find_process(int pid, struct process_info *result)
{
    struct process_info info;
    bool found = false;
    int last = 0, status;
    while ((status = process_info(last, &info)) == 1) {
        CHECK(info.id > last);
        last = info.id;
        if (info.id == pid) {
            memcpy(result, &info, sizeof(info));
            found = true;
        }
    }
    CHECK(status == 0);
    return found;
}

static void test_process_info(void)
{
    struct process_info self, info;
    struct system_info before, after;
    CHECK(system_info(&before) == 0);
    CHECK(find_process(getpid(), &self) && self.state == PROCESS_RUNNING);
    CHECK(strcmp(self.name, "usertest") == 0);

    int waiting = start_in_group("busy", "sleep", GROUP_NEW);
    int running = start_in_group("busy", "loop", waiting);
    sleep(200);
    CHECK(find_process(waiting, &info) && info.state == PROCESS_WAITING);
    CHECK(info.group == waiting && info.parent == getpid() && !info.is_essential);
    CHECK(find_process(running, &info) && info.state == PROCESS_RUNNING);
    CHECK(info.group == waiting && info.cpu_time > 0 && info.memory > 0);
    uint64_t cpu_time = info.cpu_time;
    sleep(50);
    CHECK(find_process(running, &info) && info.cpu_time > cpu_time);

    CHECK(system_info(&after) == 0 && after.uptime >= before.uptime + 250);
    CHECK(after.idle_time >= before.idle_time);
    CHECK(after.idle_time - before.idle_time < after.uptime - before.uptime);
    CHECK(after.processors >= 1 && after.processors == before.processors);
    for (unsigned i = 0; i < after.processors; i++) { /* a tick more or less is possible */
        CHECK(after.processor_idle_time[i] >= before.processor_idle_time[i]);
        CHECK(after.processor_idle_time[i] - before.processor_idle_time[i] <=
              after.uptime - before.uptime + 20);
    }
    CHECK(after.total_memory == before.total_memory && after.free_memory < after.total_memory);

    /* Only one of the group is killed. */
    CHECK(kill_process(running) == 0 && finish(running) == STATUS_KILLED);
    CHECK(!find_process(running, &info) && find_process(waiting, &info));
    CHECK(kill_process(running) == -ESRCH);
    CHECK(kill_process(waiting) == 0 && finish(waiting) == STATUS_KILLED);
    /* The first one is what the kernel has started, which can be us. */
    CHECK(process_info(0, &info) == 1 && info.is_essential && kill_process(info.id) == -EPERM);
    CHECK(kill_process(0) == -ESRCH && kill_process(-1) == -ESRCH);

    /* What a program allocates counts. */
    CHECK(find_process(getpid(), &self));
    void *memory = malloc(1 << 20);
    CHECK(memory && find_process(getpid(), &info));
    CHECK(info.memory >= self.memory && info.memory <= self.memory + (2 << 20));
    free(memory);

    CHECK(system_call(SYS_PROCESS_INFO, 0, 0, 0, 0) == -EFAULT);
    CHECK(system_call(SYS_SYSTEM_INFO, 0, 0, 0, 0) == -EFAULT);
    printf("usertest: process info ok\n");
}

static void test_groups(void)
{
    int status, first = start_in_group("busy", "sleep", GROUP_NEW);
    int second = start_in_group("busy", "loop", first);
    CHECK(try_wait(-1, &status) == 0 && try_wait(second, &status) == 0);
    CHECK(kill(second) == -ESRCH); /* it is not a group */
    CHECK(kill(first) == 0);
    CHECK(finish(second) == STATUS_KILLED && finish(first) == STATUS_KILLED);
    CHECK(try_wait(-1, &status) == -ECHILD);
    CHECK(system_call(SYS_WAIT, (uint64_t)-1, 0, 2, 0) == -EINVAL);

    char *const argv[] = { "usertest", "exit-after", "0", NULL };
    CHECK(spawn_in_group(SELF, argv, NULL, first) == -ESRCH); /* nothing is left of it */
    CHECK(spawn_in_group(SELF, argv, NULL, getpid()) == -ESRCH);
    CHECK(spawn_in_group(SELF, argv, NULL, -3) == -EINVAL);

    /* The first one can have exited already, but if it was killed, so are the others. */
    first = start_in_group("exit-after", "0", GROUP_NEW);
    sleep(50);
    second = start_in_group("busy", "sleep", first);
    sleep(10);
    CHECK(try_wait(second, &status) == 0 && kill(first) == 0);
    CHECK(finish(second) == STATUS_KILLED);
    CHECK(try_wait(-1, &status) == first && status == 0);
    first = start_in_group("busy", "sleep", GROUP_NEW);
    CHECK(kill(first) == 0);
    sleep(50);
    second = start_in_group("busy", "sleep", first);
    CHECK(finish(second) == STATUS_KILLED && finish(first) == STATUS_KILLED);
    printf("usertest: groups ok\n");
}

/* --- Pipes --------------------------------------------------------------- */

#define PATTERN_SIZE (1024 * 1024)

static uint32_t next_random(uint32_t *state)
{
    *state ^= *state << 13;
    *state ^= *state >> 17;
    *state ^= *state << 5;
    return *state;
}

/* Send a long sequence of bytes in pieces of all sizes, which can be more than fits. */
static int write_pattern(void)
{
    const size_t longest = 50000;
    uint32_t values = 1, sizes = 2;
    for (size_t left = PATTERN_SIZE; left > 0;) {
        size_t size = next_random(&sizes) % longest + 1;
        if (size > left)
            size = left;
        for (size_t i = 0; i < size; i++)
            scratch[i] = (uint8_t)next_random(&values);
        if (write(STDOUT, scratch, size) != (int64_t)size)
            return 1;
        left -= size;
    }
    return 0;
}

static int read_pattern(void)
{
    const size_t longest = 20000;
    uint32_t values = 1, sizes = 3;
    size_t total = 0;
    int64_t count;
    while ((count = read(STDIN, scratch, next_random(&sizes) % longest + 1)) > 0) {
        for (int64_t i = 0; i < count; i++) {
            if (scratch[i] != (uint8_t)next_random(&values))
                return 1;
        }
        total += (size_t)count;
    }
    return count == 0 && total == PATTERN_SIZE ? 0 : 2;
}

/* Records that several processes write at the same time: a size, and that many letters. */
struct record {
    uint16_t size;
    char letters[PIPE_ATOMIC - sizeof(uint16_t)];
};

#define RECORDS 200

static int write_records(char letter)
{
    static struct record record;
    memset(record.letters, letter, sizeof(record.letters));
    uint32_t sizes = (uint32_t)letter;
    for (int i = 0; i < RECORDS; i++) {
        record.size = (uint16_t)(next_random(&sizes) % (sizeof(record.letters) + 1));
        if (i % 8 == 0)
            record.size = sizeof(record.letters);
        int64_t size = (int64_t)sizeof(record.size) + record.size;
        if (write(STDOUT, &record, (size_t)size) != size)
            return 1;
    }
    return 0;
}

static void read_all(int fd, void *buffer, size_t size)
{
    char *bytes = buffer;
    while (size > 0) {
        int64_t count = read(fd, bytes, size);
        CHECK(count > 0);
        bytes += count;
        size -= (size_t)count;
    }
}

static void test_atomic_writes(void)
{
    int fds[2], pids[4], records[4] = { 0 };
    CHECK(pipe(fds) == 0);
    for (int i = 0; i < 4; i++) {
        char letter[] = { (char)('a' + i), '\0' };
        pids[i] = start_with("records", letter, STDIN, fds[1], GROUP_INHERIT);
    }
    close(fds[1]);
    static struct record record;
    for (int i = 0; i < 4 * RECORDS; i++) {
        read_all(fds[0], &record.size, sizeof(record.size));
        CHECK(record.size <= sizeof(record.letters));
        read_all(fds[0], record.letters, record.size);
        for (int j = 1; j < record.size; j++)
            CHECK(record.letters[j] == record.letters[0]);
        if (record.size > 0)
            records[record.letters[0] - 'a']++;
    }
    CHECK(read(fds[0], &record, 1) == 0 && close(fds[0]) == 0);
    for (int i = 0; i < 4; i++)
        CHECK(records[i] > RECORDS - 5 && finish(pids[i]) == 0);
}

/* Write until that fails, and exit with the error number. */
static int fill(void)
{
    char bytes[3000];
    memset(bytes, 'x', sizeof(bytes));
    int64_t result;
    while ((result = write(STDOUT, bytes, sizeof(bytes))) > 0)
        ;
    return (int)-result;
}

static void test_blocked_pipes(void)
{
    /* Killing processes that wait to read, and one that waits to write. */
    int fds[2];
    CHECK(pipe(fds) == 0);
    int other = start_with("busy", "read", fds[0], STDOUT, GROUP_NEW);
    sleep(10);
    int pid = start_with("busy", "read", fds[0], STDOUT, GROUP_NEW);
    sleep(10);
    CHECK(kill(pid) == 0 && finish(pid) == STATUS_KILLED);
    CHECK(kill(other) == 0 && finish(other) == STATUS_KILLED);
    pid = start_with("fill", NULL, STDIN, fds[1], GROUP_NEW);
    sleep(20);
    int status;
    CHECK(try_wait(pid, &status) == 0);
    CHECK(kill(pid) == 0 && finish(pid) == STATUS_KILLED);
    CHECK(read(fds[0], scratch, sizeof(scratch)) == 5 * 3000); /* only whole ones */

    /* The other end goes away in the meantime. */
    pid = start_with("fill", NULL, STDIN, fds[1], GROUP_INHERIT);
    sleep(20);
    CHECK(try_wait(pid, &status) == 0 && close(fds[0]) == 0 && finish(pid) == EPIPE);
    close(fds[1]);
    CHECK(pipe(fds) == 0);
    pid = start_with("read-pattern", NULL, fds[0], STDOUT, GROUP_INHERIT);
    sleep(20);
    CHECK(try_wait(pid, &status) == 0 && close(fds[1]) == 0 && finish(pid) == 2);
    close(fds[0]);
}

static void test_pipes(void)
{
    int fds[2];
    char buffer[16];
    CHECK(pipe(KERNEL_ADDRESS) == -EFAULT && pipe(NULL) == -EFAULT);
    CHECK(pipe(fds) == 0 && fds[0] == 3 && fds[1] == 4); /* the attempts left nothing open */
    CHECK(write(fds[1], "hello", 5) == 5 && write(fds[1], " you", 4) == 4);
    CHECK(read(fds[0], buffer, 3) == 3 && memcmp(buffer, "hel", 3) == 0);
    CHECK(read(fds[0], buffer, sizeof(buffer)) == 6 && memcmp(buffer, "lo you", 6) == 0);
    CHECK(read(fds[1], buffer, 1) == -EBADF && write(fds[0], buffer, 1) == -EBADF);
    CHECK(read(fds[0], buffer, 0) == 0 && write(fds[1], buffer, 0) == 0);
    struct directory_entry entry;
    CHECK(read_directory(fds[0], &entry) == -ENOTDIR);
    CHECK(console_mode(fds[0], CONSOLE_LINE_MODE) == -ENOTTY);

    CHECK(write(fds[1], "end", 3) == 3 && close(fds[1]) == 0);
    CHECK(read(fds[0], buffer, sizeof(buffer)) == 3 && memcmp(buffer, "end", 3) == 0);
    CHECK(read(fds[0], buffer, 1) == 0 && read(fds[0], buffer, 1) == 0 && close(fds[0]) == 0);
    CHECK(pipe(fds) == 0 && close(fds[0]) == 0);
    CHECK(write(fds[1], "x", 1) == -EPIPE && write(fds[1], "x", 0) == 0 && close(fds[1]) == 0);

    /* With one descriptor left, there is none for the other end. */
    int count = 0;
    while (pipe(fds) == 0)
        count++;
    CHECK(count == 30 && pipe(fds) == -EMFILE);
    CHECK(open("/", O_RDONLY) == 63 && pipe(fds) == -EMFILE);
    for (int fd = 3; fd <= 63; fd++)
        CHECK(close(fd) == 0);

    CHECK(pipe(fds) == 0);
    int writer = start_with("write-pattern", NULL, STDIN, fds[1], GROUP_INHERIT);
    int reader = start_with("read-pattern", NULL, fds[0], STDOUT, GROUP_INHERIT);
    CHECK(close(fds[0]) == 0 && close(fds[1]) == 0);
    CHECK(finish(writer) == 0 && finish(reader) == 0);

    test_atomic_writes();
    test_blocked_pipes();
    printf("usertest: pipes ok\n");
}

/* --- Memory -------------------------------------------------------------- */

static int64_t memory_end(void)
{
    return system_call(SYS_GROW, 0, 0, 0, 0);
}

static void test_growing(void)
{
    int64_t end = memory_end();
    CHECK(end > 0 && end % 4096 == 0);
    CHECK(system_call(SYS_GROW, 3 * 4096 + 1, 0, 0, 0) == end && memory_end() == end + 4 * 4096);
    uint8_t *bytes = (uint8_t *)end;
    for (int i = 0; i < 4 * 4096; i++) {
        CHECK(bytes[i] == 0);
        bytes[i] = 1;
    }
    CHECK(system_call(SYS_GROW, UINT64_MAX, 0, 0, 0) == -ENOMEM);
    CHECK(system_call(SYS_GROW, 1ul << 40, 0, 0, 0) == -ENOMEM);
    CHECK(memory_end() == end + 4 * 4096);
}

static uint64_t free_memory(void)
{
    struct system_info info;
    CHECK(system_info(&info) == 0);
    return info.free_memory;
}

static void test_messages(void)
{
    char text[MAX_MESSAGE_TEXT + 1];
    uint64_t position = 0, end = UINT64_MAX;
    int count, total = 0;
    while ((count = kernel_messages(&position, text, 100)) > 0)
        total += count;
    CHECK(count == 0 && total > 100 && position >= (uint64_t)total);
    position -= 5; /* the end can be read again, and there may be something new by now */
    CHECK(kernel_messages(&position, text, 2) == 2 && kernel_messages(&position, text, 100) >= 3);
    CHECK(kernel_messages(&end, text, 100) == 0 && end >= position);
    position = 0;
    CHECK(kernel_messages(&position, text, sizeof(text)) <= MAX_MESSAGE_TEXT);
    CHECK(kernel_messages(UNMAPPED, text, 1) == -EFAULT);
    position = 0;
    CHECK(kernel_messages(&position, UNMAPPED, 1) == -EFAULT && position == 0);
    CHECK(kernel_messages(&position, KERNEL_ADDRESS, 1) == -EFAULT && position == 0);
}

static void test_shrinking(void)
{
    const size_t size = 8 << 20;
    uint64_t start = (uint64_t)system_call(SYS_GROW, size, 0, 0, 0);
    CHECK(system_call(SYS_SHRINK, start + 1, 4096, 0, 0) == -EINVAL);
    CHECK(system_call(SYS_SHRINK, start, 4095, 0, 0) == -EINVAL);
    CHECK(system_call(SYS_SHRINK, start, size + 4096, 0, 0) == -EINVAL);
    CHECK(system_call(SYS_SHRINK, start, (uint64_t)-4096, 0, 0) == -EINVAL);
    CHECK(system_call(SYS_SHRINK, 0xFFFF800000000000, 4096, 0, 0) == -EINVAL);
    CHECK(system_call(SYS_SHRINK, 0, 4096, 0, 0) == -EINVAL);
    CHECK(system_call(SYS_SHRINK, start + 4096, 4096, 0, 0) == 0);
    CHECK(system_call(SYS_SHRINK, start, 3 * 4096, 0, 0) == -EINVAL); /* one is not there */
    CHECK(write(STDOUT, (const char *)start + 4096, 1) == -EFAULT);
    memset((char *)start, 1, 4096);
    memset((char *)start + 2 * 4096, 1, size - 2 * 4096);
    CHECK(system_call(SYS_SHRINK, start, 4096, 0, 0) == 0);
    CHECK(system_call(SYS_SHRINK, start + 2 * 4096, size - 2 * 4096, 0, 0) == 0);

    uint64_t before = free_memory();
    for (int i = 0; i < 100; i++) { /* more than there is, if it did not come back */
        char *bytes = malloc(size);
        CHECK(bytes);
        bytes[0] = bytes[size - 1] = 1;
        free(bytes);
    }
    CHECK(free_memory() + (1 << 20) > before);
}

static void test_memory(void)
{
    enum { COUNT = 64, MAX_SIZE = 5000 };
    static struct {
        uint8_t *bytes;
        size_t size;
    } blocks[COUNT];
    test_growing();
    test_shrinking();
    test_messages();

    int64_t end = 0;
    uint32_t random = 1;
    for (int i = 0; i < 20000; i++) {
        uint32_t index = next_random(&random) % COUNT;
        uint8_t *bytes = blocks[index].bytes;
        for (size_t j = 0; j < blocks[index].size; j++)
            CHECK(bytes[j] == (uint8_t)(index + j));
        free(bytes);
        size_t size = next_random(&random) % MAX_SIZE;
        bytes = malloc(size);
        CHECK(bytes && (uint64_t)bytes % 16 == 0);
        for (size_t j = 0; j < size; j++)
            bytes[j] = (uint8_t)(index + j);
        blocks[index].bytes = bytes;
        blocks[index].size = size;
        if (i == 10000)
            end = memory_end();
    }
    CHECK(memory_end() - end < 0x40000); /* what has been freed is used again */

    for (int i = 0; i < COUNT; i++)
        free(blocks[i].bytes);
    end = memory_end();
    void *large = malloc(COUNT * MAX_SIZE / 2); /* this only fits if they have been merged */
    CHECK(large && memory_end() == end);
    free(large);
    free(NULL);
    CHECK(!malloc(SIZE_MAX) && !malloc(PTRDIFF_MAX) && !malloc(1ul << 40));
    printf("usertest: memory ok\n");
}

/* --- The console --------------------------------------------------------- */

static bool in_foreground(void)
{
    struct console_info info;
    CHECK(console_info(STDIN, &info) == 0);
    return info.foreground;
}

/* What a process that is not in the foreground can do to the console: nothing. */
static int try_to_take_console(void)
{
    char *const argv[] = { "usertest", "none", NULL };
    return !in_foreground() && console_mode(STDIN, CONSOLE_RAW_MODE) == -EPERM &&
                   console_foreground(STDIN, 0, CONSOLE_LINE_MODE) == -EPERM &&
                   console_foreground(STDIN, getpid(), CONSOLE_LINE_MODE) == -EPERM &&
                   spawn_in_group(SELF, argv, NULL, GROUP_FOREGROUND) == -EPERM
               ? 0 : 1;
}

/* Pass the foreground on to processes that do the same, as long as that works. */
static int pass_on(void)
{
    char *const argv[] = { "usertest", "pass-on", NULL };
    int pid = spawn_in_group(SELF, argv, NULL, GROUP_FOREGROUND);
    return pid < 0 ? -pid : finish(pid) + 1;
}

static void test_foreground(void)
{
    CHECK(in_foreground());
    CHECK(finish(start_in_group("take-console", NULL, GROUP_NEW)) == 0);

    CHECK(console_foreground(STDIN, 0, 7) == -EINVAL);
    CHECK(console_foreground(STDIN, -1, CONSOLE_LINE_MODE) == -EINVAL);
    CHECK(console_foreground(99, 0, CONSOLE_LINE_MODE) == -EBADF);

    /* Take it back from one that is reading, and from one that has passed it on. */
    int reader = start_in_group("busy", "read", GROUP_FOREGROUND);
    sleep(10);
    CHECK(!in_foreground() && console_mode(STDIN, CONSOLE_LINE_MODE) == -EPERM);
    CHECK(console_foreground(STDIN, 0, CONSOLE_LINE_MODE) == 0 && in_foreground());
    int other = start_in_group("busy", "read", GROUP_NEW);
    CHECK(console_foreground(STDIN, other, CONSOLE_LINE_MODE) == 0 && !in_foreground());
    sleep(10);
    CHECK(kill(reader) == 0 && finish(reader) == STATUS_KILLED);
    CHECK(kill(other) == 0 && finish(other) == STATUS_KILLED);
    CHECK(console_foreground(STDIN, 0, CONSOLE_LINE_MODE) == 0 && in_foreground());

    /* Each of them replaces the one before. */
    for (int i = 0; i < 100; i++)
        CHECK(finish(start_in_group("exit-after", "0", GROUP_FOREGROUND)) == 0);

    /* The first of those are the ones that started us. */
    int status = finish(start_in_group("pass-on", NULL, GROUP_FOREGROUND));
    CHECK(status > ENOMEM + 50 && status < ENOMEM + 64);
    CHECK(console_foreground(STDIN, 0, CONSOLE_LINE_MODE) == 0 && in_foreground());
}

/* For the test in the kernel, which does the typing. */
static int read_typed(const char *expected)
{
    char text[64];
    size_t length = strlen(expected);
    return read(STDIN, text, length) == (int64_t)length && memcmp(text, expected, length) == 0
               ? 0 : 1;
}

static void test_console(void)
{
    struct console_info info;
    CHECK(console_info(STDOUT, &info) == 0);
    CHECK(info.columns >= 20 && info.rows >= 10);
    test_foreground();
    printf("\rusertest: "); /* some of the above echoes what somebody might be typing */
    CHECK(console_info(STDOUT, &info) == 0 && info.cursor_column == 10);
    CHECK(console_info(STDOUT, KERNEL_ADDRESS) == -EFAULT);
    CHECK(console_info(99, &info) == -EBADF);
    CHECK(console_mode(STDIN, 77) == -EINVAL);
    int fd = open("/etc/motd", O_RDONLY);
    CHECK(console_info(fd, &info) == -ENOTTY && console_mode(fd, CONSOLE_RAW_MODE) == -ENOTTY);
    CHECK(console_foreground(fd, 0, CONSOLE_LINE_MODE) == -ENOTTY && close(fd) == 0);
    printf("console ok\n");
}

/* --- Terminals in windows ------------------------------------------------ */

/* Whether a row shows a text, and nothing after it. */
static bool shows(int window, int row, const char *text)
{
    struct terminal_cell cells[TERMINAL_MAX_COLUMNS];
    struct terminal_state state;
    CHECK(terminal_read(window, row, 1, cells, &state) == 0);
    for (int i = 0; i < state.columns; i++) {
        if (cells[i].character != (*text ? *text++ : ' '))
            return false;
    }
    return !*text;
}

static struct terminal_state state_of(int window)
{
    struct terminal_cell cells[TERMINAL_MAX_COLUMNS];
    struct terminal_state state;
    CHECK(terminal_read(window, 0, 1, cells, &state) == 0);
    return state;
}

/* Start one of our modes in a terminal. */
static int start_there(const char *mode, const char *argument, int console, int group)
{
    char *const argv[] = { "usertest", (char *)mode, (char *)argument, NULL };
    int pid = spawn_in_group(SELF, argv, (const int[]){ console, console, console }, group);
    CHECK(pid > 0);
    return pid;
}

static void test_terminal_output(int window, int console)
{
    struct console_info info;
    struct terminal_cell cells[2 * 30];
    struct terminal_state state;
    CHECK(console_info(console, &info) == 0 && info.columns == 30 && info.rows == 4);
    fdprintf(console, "one\n\e[1;31;44mtwo");
    CHECK(terminal_read(window, 0, 2, cells, &state) == 0);
    CHECK(state.columns == 30 && state.rows == 4 && state.in_use && state.history == 0);
    CHECK(state.cursor_row == 1 && state.cursor_column == 3);
    CHECK(cells[0].character == 'o' && cells[0].foreground == 7 && cells[0].background == 0);
    CHECK(cells[30].character == 't' && cells[30].foreground == 9 && cells[30].background == 4);

    fdprintf(console, "\e[m\n3\n4\n5\n6");
    state = state_of(window);
    CHECK(state.history == 2 && state.scrolled == 2 && state.cursor_row == 3);
    CHECK(shows(window, -2, "one") && shows(window, -1, "two") && shows(window, 3, "6"));
    CHECK(shows(window, -3, "") && shows(window, 4, ""));

    /* Fewer rows move lines to the history, and more of them bring those back. */
    CHECK(terminal_resize(window, 2, 2) == 0 && console_info(console, &info) == 0);
    CHECK(info.columns == 2 && info.rows == 2);
    CHECK(shows(window, -4, "on") && shows(window, 1, "6") && state_of(window).cursor_row == 1);
    CHECK(terminal_resize(window, TERMINAL_MAX_COLUMNS, TERMINAL_MAX_ROWS) == 0);
    CHECK(shows(window, 0, "on") && shows(window, 5, "6") && state_of(window).cursor_row == 5);
    for (int i = 0; i < 2000; i++)
        fdprintf(console, "\nline %d", i);
    CHECK(shows(window, TERMINAL_MAX_ROWS - 1, "line 1999"));
    CHECK(shows(window, -state_of(window).history, "line 900"));
    CHECK(terminal_resize(window, 30, 4) == 0);
    CHECK(shows(window, 3, "line 1999") && shows(window, -996, "line 1000"));
    fdprintf(console, "\e[H\e[J");
}

static void test_terminal_input(int window, int console)
{
    int reader = start_there("read-typed", "hello\n", console, GROUP_FOREGROUND);
    CHECK(write_all(window, "helpp\b\blo\n", 10) == 0 && finish(reader) == 0);
    CHECK(shows(window, 0, "hello"));

    /* Only those that had the foreground can pass it on, even if they do not exist any more. */
    char *const argv[] = { "usertest", "none", NULL };
    const int files[3] = { console, console, console };
    CHECK(spawn_in_group(SELF, argv, files, GROUP_FOREGROUND) == -EPERM);

    /* Ctrl-C there is not for those that run here, or in the background. */
    int fds[2];
    CHECK(terminal_open(80, 25, fds) == 0);
    int victim = start_there("busy", "read", fds[1], GROUP_FOREGROUND);
    int other = start_there("busy", "sleep", fds[1], GROUP_NEW);
    CHECK(write_all(fds[0], "\3", 1) == 0 && finish(victim) == STATUS_KILLED);
    CHECK(shows(fds[0], 0, "^C") && try_wait(other, NULL) == 0);
    CHECK(kill(other) == 0 && finish(other) == STATUS_KILLED);
    CHECK(close(fds[0]) == 0 && close(fds[1]) == 0);
}

static void test_terminal_end(void)
{
    /* It is in use as long as a program can print there. */
    int fds[2];
    CHECK(terminal_open(80, 25, fds) == 0);
    int last = start_there("exit-after", "30", fds[1], GROUP_FOREGROUND);
    CHECK(close(fds[1]) == 0 && state_of(fds[0]).in_use);
    CHECK(finish(last) == 30);
    for (int i = 0; state_of(fds[0]).in_use; i++) {
        CHECK(i < 1000);
        sleep(1);
    }
    CHECK(close(fds[0]) == 0);

    /* Without the window, nothing can run there. */
    CHECK(terminal_open(80, 25, fds) == 0);
    int first = start_there("busy", "wait", fds[1], GROUP_FOREGROUND);
    int second = start_there("lines", NULL, fds[1], GROUP_NEW);
    sleep(20);
    CHECK(close(fds[0]) == 0);
    CHECK(finish(first) == STATUS_KILLED && finish(second) == STATUS_KILLED);
    CHECK(finish(start_there("busy", "sleep", fds[1], GROUP_NEW)) == STATUS_KILLED);
    CHECK(write(fds[1], "text", 4) == 4 && close(fds[1]) == 0);
}

static void test_wait_files(void)
{
    int fds[4];
    uint64_t ready;
    struct terminal_state state;
    struct terminal_cell cells[TERMINAL_MAX_COLUMNS];
    CHECK(pipe(fds) == 0 && terminal_open(30, 4, fds + 2) == 0);
    int both[2] = { fds[0], fds[2] };
    uint64_t before = uptime();
    CHECK(wait_files(both, 2, &ready, 20) == 0 && ready == 0 && uptime() - before >= 20);
    int writer = start_there("exit-after", "20", fds[3], GROUP_FOREGROUND);
    CHECK(close(fds[3]) == 0);
    CHECK(wait_files(both, 2, &ready, 5000) == 1 && ready == 2);
    CHECK(terminal_read(fds[2], 0, 1, cells, &state) == 0 && !state.in_use);
    CHECK(wait_files(both, 2, &ready, 0) == 0 && finish(writer) == 20);
    CHECK(write(fds[1], "x", 1) == 1 && wait_files(both, 2, &ready, -1) == 1 && ready == 1);
    char c;
    CHECK(read(fds[0], &c, 1) == 1 && wait_files(both, 1, &ready, 0) == 0);
    CHECK(terminal_resize(fds[2], 20, 4) == 0 && close(fds[1]) == 0);
    CHECK(wait_files(both, 2, &ready, -1) == 2 && ready == 3);
    int file = open("/etc/motd", O_RDONLY);
    CHECK(wait_files(&file, 1, &ready, -1) == 1 && close(file) == 0);
    CHECK(wait_files(both, 65, &ready, 0) == -EINVAL && wait_files(&file, 1, &ready, 0) == -EBADF);
    CHECK(wait_files(KERNEL_ADDRESS, 1, &ready, 0) == -EFAULT);
    CHECK(wait_files(both, 1, KERNEL_ADDRESS, 0) == -EFAULT);
    CHECK(close(fds[0]) == 0 && close(fds[2]) == 0);
}

static void test_terminals(void)
{
    int fds[2];
    struct terminal_cell cells[TERMINAL_MAX_COLUMNS];
    struct terminal_state state;
    CHECK(terminal_open(0, 4, fds) == -EINVAL && terminal_open(30, -1, fds) == -EINVAL);
    CHECK(terminal_open(TERMINAL_MAX_COLUMNS + 1, 4, fds) == -EINVAL);
    CHECK(terminal_open(30, TERMINAL_MAX_ROWS + 1, fds) == -EINVAL);
    CHECK(terminal_open(30, 4, KERNEL_ADDRESS) == -EFAULT);
    CHECK(terminal_open(30, 4, fds) == 0 && fds[0] == 3 && fds[1] == 4);

    CHECK(terminal_read(fds[1], 0, 1, cells, &state) == -EINVAL);
    CHECK(terminal_read(99, 0, 1, cells, &state) == -EBADF);
    CHECK(terminal_read(fds[0], 0, 0, cells, &state) == -EINVAL);
    CHECK(terminal_read(fds[0], 0, 1, KERNEL_ADDRESS, &state) == -EFAULT);
    CHECK(terminal_read(fds[0], 0, 1, cells, UNMAPPED) == -EFAULT);
    CHECK(terminal_resize(fds[0], 0, 4) == -EINVAL && terminal_resize(STDIN, 30, 4) == -EINVAL);
    CHECK(read(fds[0], cells, 1) == -EBADF && console_info(fds[0], UNMAPPED) == -ENOTTY);

    test_terminal_output(fds[0], fds[1]);
    test_terminal_input(fds[0], fds[1]);
    CHECK(close(fds[0]) == 0 && close(fds[1]) == 0);
    test_terminal_end();
    test_wait_files();
    printf("usertest: terminals ok\n");
}

/* --- The display --------------------------------------------------------- */

/* Large messages, until the other end is closed. The first bytes of each are its number. */
static int send_messages(void)
{
    int fd = desktop_connect();
    CHECK(fd >= 0);
    for (int i = 0;; i++) {
        memcpy(scratch, &i, sizeof(i));
        int64_t written = write(fd, scratch, MAX_TRANSFER - (size_t)i % 100);
        if (written == -EPIPE)
            return 9;
        CHECK(written == MAX_TRANSFER - i % 100);
    }
}

static int answer_message(void)
{
    char text[8];
    int fd = desktop_connect();
    CHECK(fd >= 0 && write(fd, "question", 8) == 8);
    CHECK(read(fd, text, 3) == -EINVAL && read(fd, text, sizeof(text)) == 6);
    CHECK(memcmp(text, "answer", 6) == 0 && read(fd, text, sizeof(text)) == 0);
    return 8;
}

static int accept_next(int display)
{
    for (;;) {
        struct event event;
        uint64_t ready;
        CHECK(wait_files(&display, 1, &ready, 5000) == 1 && ready == 1);
        int fd = desktop_accept(display);
        if (fd != -EAGAIN)
            return fd;
        while (display_event(display, &event, 0) == 1)
            ;
    }
}

/* Channels between this process, which has the display, and others. */
static void test_connections(int display)
{
    char text[8];
    uint64_t ready;
    CHECK(desktop_accept(display) == -EAGAIN && desktop_accept(STDOUT) == -EINVAL);
    int child = start("answer-message", NULL);
    int fd = accept_next(display);
    CHECK(fd >= 0 && wait_files(&fd, 1, &ready, 5000) == 1);
    CHECK(read(fd, KERNEL_ADDRESS, sizeof(text)) == -EFAULT && write(fd, text, 0) == -EINVAL);
    CHECK(read(fd, text, sizeof(text)) == 8 && memcmp(text, "question", 8) == 0);
    CHECK(read(fd, text, sizeof(text)) == -EAGAIN && wait_files(&fd, 1, &ready, 20) == 0);
    CHECK(ready == 0 && write(fd, "answer", 6) == 6 && close(fd) == 0 && finish(child) == 8);

    /* The writer has to wait when there are too many messages, but none gets lost. */
    child = start("send-messages", NULL);
    CHECK((fd = accept_next(display)) >= 0);
    sleep(50);
    for (int i = 0; i < 100; i++) {
        int number;
        CHECK(wait_files(&fd, 1, &ready, 5000) == 1);
        CHECK(read(fd, scratch, MAX_TRANSFER) == MAX_TRANSFER - i % 100);
        memcpy(&number, scratch, sizeof(number));
        CHECK(number == i);
    }
    CHECK(close(fd) == 0 && finish(child) == 9);

    /* The side of the display never waits, also when nobody reads. */
    int own = desktop_connect();
    CHECK(own >= 0 && (fd = accept_next(display)) >= 0);
    int64_t result;
    int count = 0;
    while ((result = write(fd, scratch, MAX_TRANSFER)) == MAX_TRANSFER)
        count++;
    CHECK(result == -EAGAIN && count >= 2 && read(own, scratch, MAX_TRANSFER) == MAX_TRANSFER);
    CHECK(write(fd, scratch, MAX_TRANSFER) == MAX_TRANSFER && close(own) == 0);
    CHECK(write(fd, scratch, 1) == -EPIPE && wait_files(&fd, 1, &ready, 0) == 1);
    CHECK(read(fd, scratch, 1) == 0 && close(fd) == 0);

    /* Those that have not been accepted yet are closed too. */
    CHECK((own = desktop_connect()) >= 0 && close(display) == 0);
    CHECK(read(own, scratch, 1) == 0 && close(own) == 0 && desktop_connect() == -ENODEV);
}

static bool is_now(struct display_mode mode)
{
    struct display_status status;
    CHECK(display_status(&status) == 0);
    return is_same_mode(status.now, mode);
}

/* Draw all of the screen, and one pixel too much. */
static void draw_with(int display, struct display_mode mode, const uint32_t *colours)
{
    struct display_area all = { 0, 0, mode.width, mode.height }, wrong = all;
    CHECK(display_draw(display, colours, &all) == 0);
    wrong.width++;
    CHECK(display_draw(display, colours, &wrong) == -EINVAL);
    wrong = all;
    wrong.height++;
    CHECK(display_draw(display, colours, &wrong) == -EINVAL);
}

/* Go through the resolutions, if they can be changed. Returns whether that is so. */
static bool test_resolutions(int display)
{
    struct display_status status;
    struct display_mode mode, largest = { 0, 0 };
    CHECK(display_status(&status) == 0 && is_mode(status.first) && is_now(status.first));
    CHECK(display_status(UNMAPPED) == -EFAULT && display_status(KERNEL_ADDRESS) == -EFAULT);
    CHECK(display_mode(0, UNMAPPED) == -EFAULT && display_mode(0, KERNEL_ADDRESS) == -EFAULT);
    CHECK(strlen(status.monitor) < sizeof(status.monitor));
    CHECK(display_resize(99, status.first.width, status.first.height) == -EBADF);
    CHECK(display_resize(STDOUT, status.first.width, status.first.height) == -EINVAL);

    unsigned count = 0;
    bool has_first = false;
    while (display_mode(count, &mode) == 1) {
        CHECK(mode.width > largest.width ||
              (mode.width == largest.width && mode.height > largest.height));
        has_first |= is_same_mode(mode, status.first);
        largest = mode;
        count++;
    }
    CHECK(has_first && display_mode(count, &mode) == 0 && display_mode(UINT32_MAX, &mode) == 0);
    if (!status.can_change) {
        CHECK(display_resize(display, status.first.width, status.first.height) == -ENOSYS);
        return false;
    }

    size_t size = 0;
    for (unsigned i = 0; display_mode(i, &mode) == 1; i++) {
        size_t needed = (size_t)(mode.width + 1) * (size_t)(mode.height + 1) * sizeof(uint32_t);
        if (needed > size)
            size = needed;
    }
    uint32_t *colours = malloc(size);
    CHECK(colours);
    memset(colours, 0xAA, size);
    for (unsigned i = 0; display_mode(i, &mode) == 1; i++) {
        CHECK(display_resize(display, mode.width, mode.height) == 0 && is_now(mode));
        draw_with(display, mode, colours);
    }
    free(colours);

    /* What is not in the list changes nothing. */
    CHECK(display_resize(display, largest.width + 1, largest.height) == -EINVAL);
    CHECK(display_resize(display, 0, 0) == -EINVAL && display_resize(display, -1, -1) == -EINVAL);
    CHECK(system_call(SYS_DISPLAY_RESIZE, (uint64_t)display,
                      (uint64_t)largest.width | 1ull << 32, (uint64_t)largest.height, 0) ==
          -EINVAL);
    CHECK(is_now(largest));
    return true;
}

static void write_text(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC);
    CHECK(fd >= 0 && write_all(fd, text, strlen(text)) == 0 && close(fd) == 0);
}

static bool is_mode_of(struct display_mode mode, int width, int height)
{
    return mode.width == width && mode.height == height;
}

/* The file in which the settings are kept. */
static void test_display_preferences(void)
{
    struct display_preferences before, now;
    load_display_preferences(&before);
    now = (struct display_preferences){ .mode = { 1280, 1024 }, .scale = 2,
                                        .background = 0x0A0B0C, .trial = { 16384, 1 },
                                        .wallpaper = "/a b=c", .antialiasing = false,
                                        .tint = TINT_COOL, .selection = 0x0D0E0F };
    CHECK(save_display_preferences(&now) == 0);
    memset(&now, 0, sizeof(now));
    load_display_preferences(&now);
    CHECK(is_mode_of(now.mode, 1280, 1024) && now.scale == 2 && now.background == 0x0A0B0C);
    CHECK(is_mode_of(now.trial, 16384, 1) && !now.has_wallpaper && !now.antialiasing);
    CHECK(now.tint == TINT_COOL && now.selection == 0x0D0E0F);
    CHECK(strcmp(now.wallpaper, "/a b=c") == 0);

    /* Without a resolution, there is no line for it, and the last one of several counts. */
    now.mode = now.trial = (struct display_mode){ 0, 0 };
    CHECK(save_display_preferences(&now) == 0);
    CHECK(file_contains("/etc/display.conf",
                        "scale=2\nantialiasing=0\ntint=2\nselection=0d0e0f\nbackground=0a0b0c\n"
                        "wallpaper=0\npicture=/a b=c\n"));
    write_text("/etc/display.conf", "scale=2\nscale=3\n\nbackground=FfFfFf\nresolution=800x600");
    load_display_preferences(&now);
    CHECK(now.scale == 3 && now.background == 0xFFFFFF && is_mode_of(now.mode, 800, 600));
    CHECK(!is_mode(now.trial) && now.antialiasing);

    static const char *const nonsense[] = {
        "", "scale=0\nantialiasing=2\nbackground=12345\nresolution=800\ntrial=x600\nwallpaper=2\npicture=",
        "scale=4\ntint=3\nselection=12345g\nbackground=1234567\nresolution=800x\ntrial=800x600x32",
        "scale=-1\nbackground=12345g\nresolution=16385x600\ntrial=-800x600",
        "scale=\nbackground=\nresolution=\ntrial=\npicture=home/a.png", "scale=2 \n background=000000\nresolution",
        "scale=4294967298\nresolution=0x0\ntrial=800X600",
    };
    for (size_t i = 0; i < sizeof(nonsense) / sizeof(nonsense[0]); i++) {
        write_text("/etc/display.conf", nonsense[i]);
        load_display_preferences(&now);
        CHECK(now.scale == 1 && now.background == USUAL_BACKGROUND && now.tint == TINT_GREY);
        CHECK(now.selection == USUAL_SELECTION);
        CHECK(!is_mode(now.mode) && !is_mode(now.trial) && now.has_wallpaper && now.antialiasing);
        CHECK(strcmp(now.wallpaper, USUAL_WALLPAPER) == 0);
    }
    CHECK(remove("/etc/display.conf") == 0);
    load_display_preferences(&now);
    CHECK(now.scale == 1 && now.background == USUAL_BACKGROUND && !is_mode(now.mode));
    CHECK(save_display_preferences(&before) == 0);

    CHECK(usable_scale((struct display_mode){ 1280, 960 }, 2) == 2);
    CHECK(usable_scale((struct display_mode){ 1279, 960 }, 2) == 1);
    CHECK(usable_scale((struct display_mode){ 1280, 959 }, 3) == 1);
    CHECK(usable_scale((struct display_mode){ 1920, 1440 }, 99) == 3);
    CHECK(usable_scale((struct display_mode){ 320, 200 }, -1) == 1);
}

#define BOOT_SETTINGS "/boot/limine/limine.conf"

static bool is_boot_mode(int width, int height)
{
    struct display_mode mode;
    return get_boot_mode(&mode) == 0 && is_mode_of(mode, width, height);
}

static bool starts_from_disk(void)
{
    static struct disk_info disk;
    for (unsigned i = 0; disk_info(i, &disk) == 1; i++) {
        if (strcmp(disk.path, "/") == 0)
            return true;
    }
    return false;
}

/* The settings of the boot loader. This leaves those alone that are needed for the next start. */
static void test_boot_settings(void)
{
    static char before[1024];
    int fd = starts_from_disk() ? -1 : open(BOOT_SETTINGS, O_RDONLY);
    if (fd < 0) {
        printf("usertest: settings of the boot loader left out\n");
        return;
    }
    int64_t length = read(fd, before, sizeof(before) - 1);
    CHECK(length > 0 && close(fd) == 0);
    before[length] = '\0';

    /* Afterwards, everything is as it was. */
    CHECK(is_boot_mode(0, 0) && set_boot_mode((struct display_mode){ 1024, 768 }) == 0);
    CHECK(is_boot_mode(1024, 768) && set_boot_mode((struct display_mode){ 800, 600 }) == 0);
    CHECK(is_boot_mode(800, 600) && set_boot_mode((struct display_mode){ 0, 0 }) == 0);
    CHECK(is_boot_mode(0, 0) && file_contains(BOOT_SETTINGS, before));

    /* Only the first entry for inFlux is changed. */
    write_text(BOOT_SETTINGS, "resolution: 1x1x32\n/Other\n    protocol: efi\n    resolution: 2x2\n"
                              "/inFlux\n  RESOLUTION : 640x480x32\n  Protocol: limine\n  path: a\n"
                              "  resolution: 3x3\n/inFlux\n    protocol: limine\n");
    CHECK(is_boot_mode(3, 3) && set_boot_mode((struct display_mode){ 800, 600 }) == 0);
    CHECK(file_contains(BOOT_SETTINGS,
                        "resolution: 1x1x32\n/Other\n    protocol: efi\n    resolution: 2x2\n"
                        "/inFlux\n  Protocol: limine\n    resolution: 800x600x32\n  path: a\n"
                        "/inFlux\n    protocol: limine\n"));

    /* The last line may have no end. */
    write_text(BOOT_SETTINGS, "/inFlux\nprotocol: limine");
    CHECK(set_boot_mode((struct display_mode){ 800, 600 }) == 0 && is_boot_mode(800, 600));
    CHECK(file_contains(BOOT_SETTINGS, "/inFlux\nprotocol: limine\n    resolution: 800x600x32\n"));

    /* Without an entry for inFlux, nothing is changed. */
    struct display_mode mode;
    write_text(BOOT_SETTINGS, "timeout: 1\nprotocol: limine\n/Other\n    protocol: efi\n");
    CHECK(get_boot_mode(&mode) == -EINVAL);
    CHECK(set_boot_mode((struct display_mode){ 800, 600 }) == -EINVAL);
    CHECK(file_contains(BOOT_SETTINGS, "timeout: 1\nprotocol: limine\n/Other\n    protocol: efi\n"));
    CHECK(open("/boot/limine/limine.new", O_RDONLY) == -ENOENT);
    CHECK(remove(BOOT_SETTINGS) == 0 && get_boot_mode(&mode) == -ENOENT);
    CHECK(set_boot_mode((struct display_mode){ 800, 600 }) == -ENOENT);
    write_text(BOOT_SETTINGS, before);
}

static void test_display(void)
{
    struct display_info info;
    int fd = display_open(&info);
    if (fd == -ENODEV || fd == -EBUSY) { /* there is no screen, or this runs in the desktop */
        printf("usertest: display skipped, %s\n", error_text(fd));
        return;
    }
    CHECK(fd >= 0 && info.width > 0 && info.height > 0 && display_open(&info) == -EBUSY);

    size_t size = (size_t)info.width * (size_t)info.height * sizeof(uint32_t);
    uint32_t *colours = malloc(size);
    CHECK(colours);
    memset(colours, 0x55, size);
    struct display_area all = { 0, 0, info.width, info.height }, wrong = all, none = { 0 };
    CHECK(display_draw(fd, colours, &all) == 0 && display_draw(fd, colours, &none) == 0);
    CHECK(display_draw(fd, UNMAPPED, &all) == -EFAULT);
    CHECK(display_draw(fd, colours, UNMAPPED) == -EFAULT);
    wrong.x = 1;
    CHECK(display_draw(fd, colours, &wrong) == -EINVAL);
    wrong = (struct display_area){ 0, INT32_MAX, 1, INT32_MAX };
    CHECK(display_draw(fd, colours, &wrong) == -EINVAL);
    CHECK(display_draw(STDOUT, colours, &all) == -EINVAL);
    CHECK(display_draw(99, colours, &all) == -EBADF);
    free(colours);

    /* Somebody might be using the mouse, so there can be other events. */
    struct event event;
    CHECK(display_event(fd, KERNEL_ADDRESS, 0) == -EFAULT && read(fd, &event, 1) == -EINVAL);
    while (display_event(fd, &event, 0) == 1)
        ;
    uint64_t before = uptime();
    CHECK(display_event(fd, &event, 20) == 1 || uptime() - before >= 20);

    /* This closes the display, and whoever opens it next gets the first resolution again. */
    bool can_change = test_resolutions(fd);
    test_connections(fd);
    CHECK(power(77) == -EINVAL && is_now((struct display_mode){ info.width, info.height }));
    struct display_info again;
    CHECK((fd = display_open(&again)) >= 0 && close(fd) == 0);
    CHECK(again.width == info.width && again.height == info.height);
    test_display_preferences();
    test_boot_settings();
    printf("usertest: display ok%s\n", can_change ? "" : ", with only one resolution");
}

/* --- The clock ----------------------------------------------------------- */

static void test_time(void)
{
    struct date_time now;
    CHECK(current_time(&now) == 0);
    CHECK(now.month >= 1 && now.month <= 12 && now.day >= 1 && now.day <= 31);
    CHECK(now.hour <= 23 && now.minute <= 59 && now.second <= 59);
    CHECK(current_time(KERNEL_ADDRESS) == -EFAULT && current_time(UNMAPPED) == -EFAULT);
    printf("usertest: time ok\n");
}

/* --- Sound --------------------------------------------------------------- */

/* 100 ms of silence, which everything here plays. */
#define SILENCE_SIZE (SOUND_RATE / 10 * SOUND_FRAME_SIZE)

/* Write more than is stored in advance, until somebody ends this. */
static int play_for_ever(void)
{
    static const uint8_t silence[SILENCE_SIZE];
    int sound = sound_open(SOUND_RATE);
    CHECK(sound >= 0);
    while (write_all(sound, silence, sizeof(silence)) == 0)
        ;
    return 1;
}

/* The volume, while something is played, and the file in which it is kept. */
static void test_sound_settings(void)
{
    static struct sound_info info;
    struct sound_preferences before, preferences;
    CHECK(sound_info(&info) == 0 && info.chip != 0);
    CHECK(info.output_count > 0 && info.output_count <= SOUND_MAX_OUTPUTS);
    CHECK(sound_info(UNMAPPED) == -EFAULT && sound_info(KERNEL_ADDRESS) == -EFAULT);
    CHECK(configure_sound(UNMAPPED) == -EFAULT && configure_sound(KERNEL_ADDRESS) == -EFAULT);
    struct sound_settings usual = info.settings;
    CHECK(configure_sound(&(struct sound_settings){ .volume = -1 }) == -EINVAL);
    CHECK(configure_sound(&(struct sound_settings){ .volume = SOUND_MAX_VOLUME + 1 }) == -EINVAL);
    CHECK(sound_info(&info) == 0 && info.settings.volume == usual.volume);

    int sound = sound_open(SOUND_RATE);
    CHECK(sound >= 0 && write_all(sound, scratch, SILENCE_SIZE) == 0);
    for (int volume = 0; volume <= SOUND_MAX_VOLUME; volume++) {
        struct sound_settings settings = { .volume = volume, .is_muted = volume % 2 };
        CHECK(configure_sound(&settings) == 0 && sound_info(&info) == 0);
        CHECK(info.settings.volume == volume && info.settings.is_muted == volume % 2);
    }
    CHECK(close(sound) == 0);
    CHECK(configure_sound(&usual) == 0);

    load_sound_preferences(&before);
    preferences = (struct sound_preferences){ { .volume = 7, .is_muted = 1 }, false };
    CHECK(save_sound_preferences(&preferences) == 0);
    load_sound_preferences(&preferences);
    CHECK(preferences.settings.volume == 7 && preferences.settings.is_muted);
    CHECK(!preferences.has_startup_sound);
    int fd = open("/etc/sound.conf", O_WRONLY | O_TRUNC); /* only one line makes sense */
    CHECK(fd >= 0 && write_all(fd, "volume=101\nnonsense\n\nmuted=1\nstartup=", 39) == 0);
    CHECK(close(fd) == 0);
    load_sound_preferences(&preferences);
    CHECK(preferences.settings.volume == SOUND_USUAL_VOLUME && preferences.settings.is_muted);
    CHECK(preferences.has_startup_sound);
    CHECK(remove("/etc/sound.conf") == 0);
    load_sound_preferences(&preferences);
    CHECK(preferences.settings.volume == SOUND_USUAL_VOLUME && !preferences.settings.is_muted);
    CHECK(save_sound_preferences(&before) == 0);
}

static void test_sound(void)
{
    CHECK(sound_open(0) < 0 && sound_open(1) < 0 && sound_open(UINT32_MAX) < 0);
    int sound = sound_open(SOUND_RATE);
    if (sound == -ENODEV) {
        printf("usertest: sound left out, as there is no card\n");
        return;
    }
    CHECK(sound >= 0 && sound_open(SOUND_RATE) == -EBUSY);
    CHECK(read(sound, scratch, 4) == -EBADF);
    CHECK(write(sound, UNMAPPED, 4) == -EFAULT && write(sound, KERNEL_ADDRESS, 4) == -EFAULT);
    CHECK(close(sound) == 0); /* without having played anything */

    /* Closing waits until it has been played, also if that does not end with a whole sample. */
    memset(scratch, 0, sizeof(scratch));
    sound = sound_open(SOUND_RATE);
    CHECK(sound >= 0);
    uint64_t start_time = uptime();
    CHECK(write_all(sound, scratch, 2 * SILENCE_SIZE + 1) == 0);
    CHECK(close(sound) == 0);
    uint64_t time = uptime() - start_time;
    CHECK(time >= 200 && time < 1000);

    /* More than fits at once, with pauses in which it runs out. */
    sound = sound_open(SOUND_RATE);
    CHECK(sound >= 0);
    start_time = uptime();
    for (int i = 0; i < 2; i++) {
        CHECK(write_all(sound, scratch, SILENCE_SIZE) == 0);
        sleep(200);
    }
    CHECK(write_all(sound, scratch, sizeof(scratch)) == 0);
    CHECK(close(sound) == 0);
    CHECK(uptime() - start_time >= 400 + sizeof(scratch) * 100 / SILENCE_SIZE);

    /* Killing a process does not wait. */
    int pid = start_in_group("play", NULL, GROUP_NEW);
    sleep(300);
    CHECK(sound_open(SOUND_RATE) == -EBUSY);
    start_time = uptime();
    CHECK(kill(pid) == 0);
    CHECK(finish(pid) == STATUS_KILLED);
    CHECK(uptime() - start_time < 200);
    sound = sound_open(SOUND_RATE);
    CHECK(sound >= 0 && close(sound) == 0);
    test_sound_settings();
    printf("usertest: sound ok\n");
}

/* --- Graphics -------------------------------------------------------------- */

#define IMAGE_SIZE 50 /* the card has to use more than that for each row */

static bool gpu_has_screen;

static int open_gpu(void)
{
    static struct gpu_info info;
    int gpu = (int)system_call(SYS_GPU_OPEN, (uint64_t)&info, 0, 0, 0);
    gpu_has_screen = gpu >= 0 && info.has_screen;
    return gpu;
}

static int64_t resize_image(int gpu, uint64_t width, uint64_t height)
{
    return system_call(SYS_GPU_RESIZE, (uint64_t)gpu, width, height, 0);
}

static int64_t read_image(int gpu, void *colours)
{
    return system_call(SYS_GPU_READ, (uint64_t)gpu, (uint64_t)colours, 0, 0);
}

static int64_t set_texture(int gpu, uint64_t number, const void *texture)
{
    return system_call(SYS_GPU_TEXTURE, (uint64_t)gpu, number, (uint64_t)texture, 0);
}

static int64_t draw(int gpu, const void *draws, uint64_t draw_count, const void *vertices,
                    uint64_t vertex_count)
{
    return system_call_5(SYS_GPU_DRAW, (uint64_t)gpu, (uint64_t)draws, draw_count,
                         (uint64_t)vertices, vertex_count);
}

static int64_t update_texture(int gpu, uint64_t number, const void *update)
{
    return system_call(SYS_GPU_UPDATE, (uint64_t)gpu, number, (uint64_t)update, 0);
}

static int64_t show(int gpu, int display, const void *areas, uint64_t count, uint64_t flags)
{
    return system_call_5(SYS_GPU_SHOW, (uint64_t)gpu, (uint64_t)display, (uint64_t)areas, count,
                         flags);
}

/* Two triangles that cover the image, in a colour that is 0xFFFF0033. */
static struct gpu_vertex corners[6];
static const struct gpu_draw whole_image = {
    .count = 6,
    .scale = { IMAGE_SIZE / 2, IMAGE_SIZE / 2, 1 },
    .offset = { IMAGE_SIZE / 2, IMAGE_SIZE / 2, 0 },
    .scissor_width = IMAGE_SIZE,
    .scissor_height = IMAGE_SIZE,
    .texture = -1,
    .alpha_test = GPU_ALWAYS,
    .depth_test = GPU_ALWAYS,
    .source_factor = GPU_ONE,
    .colour_mask = 0xF,
};

static void prepare_corners(void)
{
    for (int i = 0; i < 6; i++) {
        float x = i == 1 || i == 3 || i == 4 ? 1 : -1, y = i == 2 || i == 4 || i == 5 ? 1 : -1;
        corners[i] = (struct gpu_vertex){ .position = { x, y, 0, 1 }, .colour = { 1, 0, 0.2f, 1 },
                                          .texture = { 0.5f, 0.5f, 1 }, .fog = 1 };
    }
}

static bool image_is(int gpu, uint32_t colour)
{
    static uint32_t image[IMAGE_SIZE * IMAGE_SIZE];
    memset(image, 0, sizeof(image));
    CHECK(read_image(gpu, image) == 0);
    for (int i = 0; i < IMAGE_SIZE * IMAGE_SIZE; i++)
        if (image[i] != colour)
            return false;
    return true;
}

static int draw_for_ever(void)
{
    int gpu = open_gpu();
    prepare_corners();
    CHECK(gpu >= 0 && resize_image(gpu, IMAGE_SIZE, IMAGE_SIZE) == 0);
    while (draw(gpu, &whole_image, 1, corners, 6) == 0 && image_is(gpu, 0xFFFF0033))
        ;
    return 1;
}

static void test_bad_draws(int gpu)
{
    CHECK(draw(gpu, UNMAPPED, 1, corners, 6) == -EFAULT);
    CHECK(draw(gpu, KERNEL_ADDRESS, 1, corners, 6) == -EFAULT);
    CHECK(draw(gpu, &whole_image, 1, UNMAPPED, 6) == -EFAULT);
    CHECK(draw(gpu, &whole_image, 1, KERNEL_ADDRESS, 6) == -EFAULT);
    CHECK(draw(gpu, &whole_image, GPU_MAX_DRAWS + 1, corners, 6) == -EINVAL);
    CHECK(draw(gpu, &whole_image, UINT64_MAX, corners, 6) == -EINVAL);
    CHECK(draw(gpu, &whole_image, 1, corners, GPU_MAX_VERTICES + 1) == -EINVAL);
    CHECK(draw(gpu, &whole_image, 1, corners, 5) == -EINVAL);

    /* One wrong number each, at the place of some member. */
    static const struct {
        size_t place;
        uint32_t value;
    } mistakes[] = {
        { offsetof(struct gpu_draw, first), 1 },
        { offsetof(struct gpu_draw, first), UINT32_MAX - 5 },
        { offsetof(struct gpu_draw, count), 5 },
        { offsetof(struct gpu_draw, count), UINT32_MAX },
        { offsetof(struct gpu_draw, scissor_x), 1 },
        { offsetof(struct gpu_draw, scissor_y), UINT32_MAX - IMAGE_SIZE + 1 },
        { offsetof(struct gpu_draw, scissor_width), IMAGE_SIZE + 1 },
        { offsetof(struct gpu_draw, scissor_height), UINT32_MAX },
        { offsetof(struct gpu_draw, texture), 5 }, /* there is none with this number */
        { offsetof(struct gpu_draw, texture), GPU_MAX_TEXTURES },
        { offsetof(struct gpu_draw, texture), (uint32_t)-2 },
        { offsetof(struct gpu_draw, min_filter), GPU_FILTERS },
        { offsetof(struct gpu_draw, mag_filter), GPU_NEAREST_IN_NEAREST_LEVEL },
        { offsetof(struct gpu_draw, wrap_s), GPU_WRAPS },
        { offsetof(struct gpu_draw, wrap_t), UINT32_MAX },
        { offsetof(struct gpu_draw, combine_colour), GPU_COMBINATIONS },
        { offsetof(struct gpu_draw, combine_alpha), GPU_DECAL },
        { offsetof(struct gpu_draw, alpha_test), GPU_COMPARISONS },
        { offsetof(struct gpu_draw, depth_test), GPU_COMPARISONS },
        { offsetof(struct gpu_draw, source_factor), GPU_FACTORS },
        { offsetof(struct gpu_draw, target_factor), GPU_FACTORS },
        { offsetof(struct gpu_draw, colour_mask), 0x10 },
    };
    for (size_t i = 0; i < sizeof(mistakes) / sizeof(mistakes[0]); i++) {
        struct gpu_draw draws[2] = { whole_image, whole_image };
        memcpy((uint8_t *)&draws[1] + mistakes[i].place, &mistakes[i].value, sizeof(uint32_t));
        if (draw(gpu, draws, 2, corners, 6) != -EINVAL) {
            printf("usertest: mistake %lu in a draw has not been noticed\n", i);
            exit(1);
        }
    }
}

static void test_textures(int gpu)
{
    static const uint32_t colours[4] = { 0xFF112233, 0xFF112233, 0xFF112233, 0xFF112233 };
    struct gpu_texture texture = { 2, 2, 2, 0, { colours, colours } };
    CHECK(set_texture(gpu, 5, &texture) == 0);
    CHECK(set_texture(gpu, GPU_MAX_TEXTURES, &texture) == -EINVAL);
    CHECK(set_texture(gpu, 5, UNMAPPED) == -EFAULT);
    CHECK(set_texture(gpu, 5, KERNEL_ADDRESS) == -EFAULT);
    struct gpu_draw textured = whole_image;
    textured.texture = 5;
    textured.combine_colour = textured.combine_alpha = GPU_TEXTURE;
    CHECK(draw(gpu, &textured, 1, corners, 6) == 0 && image_is(gpu, 0xFF112233));

    static const struct gpu_texture bad[] = {
        { 0, 2, 1, 0, { colours } }, { 2, 3, 2, 0, { colours, colours } },
        { 2, 2, 0, 0, { colours } }, { 2, 2, 3, 0, { colours, colours, colours } },
        { 2 * GPU_MAX_TEXTURE_SIZE, 1, 2, 0, { colours, colours } },
        { GPU_MAX_PICTURE_SIZE + 1, 1, 1, 0, { colours } },
        { 2, 2, UINT32_MAX, 0, { colours } },
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        CHECK(set_texture(gpu, 5, &bad[i]) == -EINVAL);
    texture.levels[1] = KERNEL_ADDRESS;
    CHECK(set_texture(gpu, 5, &texture) == -EFAULT);
    CHECK(draw(gpu, &textured, 1, corners, 6) == -EINVAL); /* it is not there any more */
    CHECK(set_texture(gpu, 5, NULL) == 0 && set_texture(gpu, 5, NULL) == 0);
}

/* Parts of a texture that has only one level, so that any size will do. */
static void test_updates(int gpu)
{
    static uint32_t colours[2 * 7];
    for (int i = 0; i < 2 * 7; i++)
        colours[i] = i % 7 < 3 ? 0xFF445566 : 0xFFFFFFFF; /* each row has 3 and a gap */
    const struct gpu_texture texture = { 3, 5, 1, 0, { NULL } };
    struct gpu_update update = { 0, 0, 3, 1, colours, 7 };
    CHECK(update_texture(gpu, 6, &update) == -EINVAL); /* there is none with this number */
    CHECK(set_texture(gpu, 6, &texture) == 0);
    CHECK(update_texture(gpu, GPU_MAX_TEXTURES, &update) == -EINVAL);
    CHECK(update_texture(gpu, 6, UNMAPPED) == -EFAULT);
    CHECK(update_texture(gpu, 6, KERNEL_ADDRESS) == -EFAULT);

    const struct gpu_update bad[] = {
        { 0, 0, 0, 1, colours, 7 }, { 0, 0, 1, 0, colours, 7 }, { 1, 0, 3, 1, colours, 7 },
        { 0, 4, 1, 2, colours, 7 }, { 4, 0, 1, 1, colours, 7 }, { 0, 5, 1, 1, colours, 7 },
        { UINT32_MAX, 0, 1, 1, colours, 7 }, { 0, UINT32_MAX, 1, 1, colours, 7 },
        { 0, 0, UINT32_MAX, 1, colours, 7 }, { 0, 0, 1, UINT32_MAX, colours, 7 },
        { 0, 0, 1, 2, colours, UINT64_MAX },
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
        CHECK(update_texture(gpu, 6, &bad[i]) == -EINVAL);
    update.colours = UNMAPPED;
    CHECK(update_texture(gpu, 6, &update) == -EFAULT);
    update.colours = KERNEL_ADDRESS;
    CHECK(update_texture(gpu, 6, &update) == -EFAULT);

    update.colours = colours;
    update.height = 2;
    for (update.y = 0; update.y < 4; update.y++)
        CHECK(update_texture(gpu, 6, &update) == 0);
    struct gpu_draw textured = whole_image;
    textured.texture = 6;
    textured.combine_colour = textured.combine_alpha = GPU_TEXTURE;
    CHECK(draw(gpu, &textured, 1, corners, 6) == 0 && image_is(gpu, 0xFF445566));
    CHECK(set_texture(gpu, 6, NULL) == 0);
    CHECK(update_texture(gpu, 6, &update) == -EINVAL);
}

static void test_showing(int gpu)
{
    const struct display_area area = { 0, 0, IMAGE_SIZE, IMAGE_SIZE };
    struct display_info info;
    CHECK(show(gpu, 1000, &area, 1, 0) == -EBADF && show(gpu, STDIN, &area, 1, 0) == -EINVAL);
    int display = display_open(&info);
    CHECK(display >= 0 && show(display, display, &area, 1, 0) == -EINVAL);
    if (!gpu_has_screen) {
        CHECK(show(gpu, display, &area, 1, 0) < 0);
    } else {
        const struct display_area bad[] = {
            { 0, 0, 0, 1 }, { 0, 0, 1, 0 }, { -1, 0, 1, 1 }, { 0, -1, 1, 1 }, { 0, 0, -1, 1 },
            { 0, 0, 1, INT32_MIN }, { 1, 0, IMAGE_SIZE, 1 }, { 0, 1, 1, IMAGE_SIZE },
            { INT32_MAX, 0, 1, 1 }, { 1, 1, INT32_MAX, INT32_MAX },
        };
        for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            const struct display_area both[2] = { area, bad[i] };
            CHECK(show(gpu, display, both, 2, 0) == -EINVAL);
        }
        CHECK(show(gpu, display, UNMAPPED, 1, 0) == -EFAULT);
        CHECK(show(gpu, display, KERNEL_ADDRESS, 1, 0) == -EFAULT);
        CHECK(show(gpu, display, &area, GPU_MAX_AREAS + 1, 0) == -EINVAL);
        CHECK(show(gpu, display, &area, UINT64_MAX, 0) == -EINVAL);
        CHECK(show(gpu, display, &area, 1, 2) == -EINVAL);
        CHECK(show(gpu, display, NULL, 0, 0) == 0);
        for (int i = 0; i < 100; i++)
            CHECK(show(gpu, display, &area, 1, i % 2 ? GPU_SMOOTH : 0) == 0);
        CHECK(image_is(gpu, 0xFFFF0033)); /* it stays as it is */
    }
    CHECK(close(display) == 0);
}

/* Use up the memory of the card. */
static void test_large_images(void)
{
    int gpus[64], count = 0;
    int64_t error = 0;
    while (error == 0) {
        int gpu = open_gpu();
        error = gpu < 0 ? gpu : resize_image(gpu, GPU_MAX_SIZE, GPU_MAX_SIZE);
        if (gpu >= 0)
            gpus[count++] = gpu;
    }
    CHECK(count > 1 && (error == -ENOMEM || error == -EMFILE));
    while (count > 0)
        CHECK(close(gpus[--count]) == 0);
}

static void test_graphics_card(int gpu)
{
    CHECK(system_call(SYS_GPU_OPEN, (uint64_t)UNMAPPED, 0, 0, 0) == -EFAULT);
    CHECK(system_call(SYS_GPU_OPEN, (uint64_t)KERNEL_ADDRESS, 0, 0, 0) == -EFAULT);
    CHECK(read(gpu, scratch, 4) == -EINVAL);
    prepare_corners();
    CHECK(draw(gpu, &whole_image, 1, corners, 6) == -EINVAL); /* there is no image yet */
    CHECK(read_image(gpu, scratch) == -EINVAL);
    CHECK(resize_image(gpu, 0, 1) == -EINVAL && resize_image(gpu, 1, 0) == -EINVAL);
    CHECK(resize_image(gpu, GPU_MAX_SIZE + 1, 1) == -EINVAL);
    CHECK(resize_image(gpu, 1, UINT64_MAX) == -EINVAL);
    CHECK(resize_image(gpu, IMAGE_SIZE, IMAGE_SIZE) == 0);
    CHECK(read_image(gpu, UNMAPPED) == -EFAULT && read_image(gpu, KERNEL_ADDRESS) == -EFAULT);
    test_bad_draws(gpu);
    test_textures(gpu);
    test_large_images();
    CHECK(draw(gpu, NULL, 0, NULL, 0) == 0);
    test_updates(gpu);
    CHECK(draw(gpu, &whole_image, 1, corners, 6) == 0 && image_is(gpu, 0xFFFF0033));
    test_showing(gpu);
    CHECK(close(gpu) == 0);
}

/* gltest draws some pictures and checks them. */
static void test_pictures(void)
{
    int output = open("/output", O_WRONLY | O_CREAT);
    CHECK(output >= 0);
    char *const argv[] = { "gltest", NULL };
    const int fds[3] = { STDIN, output, output };
    int status = finish(spawn("/bin/gltest", argv, fds));
    close(output);
    if (status != 0) {
        output = open("/output", O_RDONLY);
        int64_t length = read(output, scratch, sizeof(scratch) - 1);
        printf("usertest: gltest has failed:\n%.*s", (int)(length > 0 ? length : 0), scratch);
        exit(1);
    }
    CHECK(remove("/output") == 0);
}

static void test_graphics(void)
{
    CHECK(resize_image(STDIN, 1, 1) == -EINVAL && read_image(1000, scratch) == -EBADF);
    CHECK(set_texture(1000, 0, NULL) == -EBADF && draw(STDIN, NULL, 0, NULL, 0) == -EINVAL);
    CHECK(update_texture(1000, 0, NULL) == -EBADF && show(1000, STDIN, NULL, 0, 0) == -EBADF);
    int gpu = open_gpu();
    if (gpu == -ENODEV) {
        printf("usertest: only the processor draws, as there is no graphics card for that\n");
        test_pictures();
    } else {
        CHECK(gpu >= 0);
        test_graphics_card(gpu);
        /* Two programs at the same time must not get in each other's way. */
        int pid = start_in_group("draw", NULL, GROUP_NEW);
        test_pictures();
        CHECK(kill(pid) == 0 && finish(pid) == STATUS_KILLED);
    }
    printf("usertest: graphics ok\n");
}

/* --- The shell and the commands ------------------------------------------ */

static const char script[] =
    "echo one  two 'three  \"four' \"five $? \\\" '6' \\n\" sev\\ en a\"b\"'c' '' # comment\n"
    "\n"
    "  # nothing\n"
    "echo a;echo b ; ;echo c;\n"
    "mkdir /s /s/d; cd /s; pwd\n"
    "echo first > a; echo second >>a; cat<a\n"
    "cp a b; mv b c; ls\n"
    "ls -l . c\n"
    "echo > 'with space'; touch .hidden; ls; ls -a; rm 'with space' .hidden\n"
    "cat missing a missing; echo $?\n"
    "missing; echo $?; echo $?\n"
    "/etc/motd; echo $?\n"
    "cd missing; cd /etc/motd; pwd\n"
    "/bin/usertest exit-after 9; echo \"[$?]\"; /bin/usertest misbehave a; echo $?\n"
    "cp a a; cp a ./../s/a; cp d a; cp a c none; cat a\n"
    "cp a c d; ls d; mv d e; mv e/a e/c .; ls -l e a c\n"
    "mv e e/f; mv none a; mv a e; ls e; mv e/a .\n"
    "rmdir a; rm e; mkdir e/f; touch e/f/g; rmdir e; rm -r e; rm -f e a/e; rm e; ls\n"
    "cat none > out 2> errors; cat none 2>> errors; cat errors; echo $? 1>out; cat out\n"
    "> empty; ls -l empty; < none\n"
    "echo \"open; echo no\n"
    "echo no; echo no || ; echo no\n"
    "echo no && && echo no\n"
    "echo no && # echo no\n"
    "echo no; || echo no\n"
    "echo no ||| echo no\n"
    "echo no; echo no && echo no & echo no\n"
    "echo no; x=no echo $x\n"
    "echo no; x=no $none\n"
    "echo no | x=no\n"
    "x=no & echo no\n"
    "echo no; echo \"${x\"\n"
    "echo ${} no\n"
    "echo ${x-no}\n"
    "echo no | | echo no\n"
    "echo no |\n"
    "| echo no\n"
    "& echo no\n"
    "echo no >; echo no\n"
    "echo 'echo in a script; cat < a; exit 7; echo no' > run; sh run; echo $?\n"
    "sh none; echo $?\n"
    "sleep 0.05; echo $?; sleep x; echo $?; echo -n x; echo y\n"
    "echo one | cat | cat; echo 'two | three & four' \\| \\& | wc; echo five|grep six; echo $?\n"
    "cat a | head -n 1 | grep -v second > c; cat c; ls | grep u | cat; wc a c\n"
    "missing | echo last; echo $?; echo first | missing; echo $?; cat none | cat; echo $?\n"
    "cat < none | wc; > empty | cat; cat < a | grep o | cat < c; echo no > c | cat; cat c\n"
    "/bin/usertest lines | head -n 2; echo $?; /bin/usertest misbehave a | cat; echo $?\n"
    "cat run | sh; echo $?; help | head -n 1; history | cat; ls | help; cd / | cat; pwd\n"
    "sleep 0.05 & echo b & sleep 0.1; cat & echo c; missing & help & echo $?; jobs; fg\n"
    "kill; kill %1; kill 0 x 1000000; echo $?; sleep 0.05 | cat &sleep 0.1 # &\n"
    "cd none 2> errors; fg 2>> errors; kill %1 0 2>> errors; exit x 2>> errors; echo errors:\n"
    "cat errors\n"
    "grep; head -n x; echo $?; grep first a c; grep '' a | wc; grep a none; echo $?\n"
    "sh /bin; echo $?; echo 'exit 256; exit 1x; exit 255' > run; sh run; echo $?\n"
    "mkdir t t/u; echo 1 > t/v; echo 2 > t/u/w; cp t x; cp -r t x; cp -r t x; cat x/t/u/w\n"
    "cp -r t t/u; ls x x/t t/u t/u/t t/u/t/u; cp -r t a; cp -r t ./../s; rm -r x; mkdir x x/a\n"
    "cp -r a none t x; echo $?; ls x x/t; cp -r x/t/.. t; ls t\n"
    "cd t/u; cp -r .. /s/x/a; ls /s/x/a\n"
    "cp -x a c; cp -r a; cp -r a t none; mkfs; mkfs none; mkfs -n 'a b/c' x none; cd /s\n"
    "cd /; rm -r /s; ls /s\n"
    "mkdir /w /w/d /w/e; cd /w; touch b a.c a.b .h 'a b' d/x.c e/x.c e/y 'q*r' qxr [z\n"
    "echo *; echo .*; echo */ */*.c ./*/y /w/?; echo d/../[a-c] *//x.c */../b\n"
    "echo a?? [a-c]* [!a-z]* *[.]b [^q]?? [b-]\n"
    "echo \"q*\"? q\\*? 'q'[*]r q[!\"*\"]r a[' '-.]* **q**r*\n"
    "echo '*' \"?\" \\*.c [ [] a[b [] [!] [d/x.c] \"[a-z]\" '['b]\n"
    "echo no *.none > out; echo $?; ls out; echo no | cat *.none; echo *x*/; echo b/* [d]x\n"
    "echo no > a.?; echo text > ?\\*?; cat < q[*]r; echo more >> q'*'*; cat q\\*r; > none?\n"
    "cd d*; pwd; cd ..; cd *; /bin/ech[o] hi | cat; grep '' */* q*r | cat\n"
    "mkdir n; cd n; touch 1 2; echo *; rm *; cd ..; rmdir n; touch a\303\244b a\342\202\254b\n"
    "echo a?b a[\303\240-\303\266]b a[!\303\244]b; echo a??b\n"
    "cp *.? d; ls d; rm -r *; ls -a; cd /; rm -r /w\n"
    "mkdir /v; cd /v; echo a && echo b || echo no; cat none || echo c && echo d\n"
    "cat none && echo no; echo $?; cat none && echo no || echo e $? && cat none || echo f $?\n"
    "echo g || echo no && echo h||echo no&&echo i;echo j; cat none && echo no && echo no; echo $?\n"
    "cd none || pwd && missing || echo $?\n"
    "echo *.none || echo k | cat && echo l; sleep 0.01 &pwd &&pwd\n"
    "echo 'cat none && exit 1; echo m && exit 5 || exit 6; echo no' > run\n"
    "sh run || echo $? && rm run\n"
    "a=1; echo $a ${a}2 \"$a\" '$a' \\$a $a$a \"${a}b\" \"\\$a\" $ab. $ $$ $1 a$ \"$\" ${?}0\n"
    "echo $a#b $a # $a\n"
    "b='two  words'; echo $b \"$b\"; b=; echo x $b \"$b\" y\n"
    "$b; echo $?; $b echo z | $b cat; $b | cat\n"
    "b='*  ? > \"$a\" | \\'; echo $b; touch '*x' yx\n"
    "b='*'; echo $b $b* *${b}x \"$b\"* [$b]x; c=*; echo $c\n"
    "a=x b=$a$a c=$b/$a ; echo $a $b $c\n"
    "a=$a$a a=$a$a; set | cat; unset a none c; echo -$a- $c; set\n"
    "unset 1 b= b; echo $?; unset; set b; echo $?; set\n"
    "cat none; s=$?; echo $? $s; cat none || s=2$?; echo $s\n"
    "e=echo; $e n > $e; cat ec${h}ho; cat < $none; s=1 > $e && wc $e; x=\\$e; echo $x\n"
    "_a1=r; echo $_a1 ${_a1}_a1 $_a1-; 1a=s; a-b=s; a =s; 'a'=s; echo a=$_a1 b=\n"
    "l=0123456789abcdef; l=$l$l$l$l; l=$l$l$l$l; l=$l$l$l$l; l=$l$l$l$l\n"
    "echo $l | wc; m=$l$l; echo $m | wc\n"
    "echo $m$_a1 || echo no; echo no\n"
    "echo $?; n=$l || echo t; echo $n u; unset m; n=$l\n"
    "echo $n | wc; cd /; rm -r /v; echo echo '$l' v | sh\n"
    "cd; pwd; cd /; cd ~; pwd; cd /; echo ~ ~/a \"~\" '~' \\~ a~ ~a ~\"/a\" x=~ ~;echo ~|cat; echo ~*\n"
    "h=~ i=~/b j=a~ k=\"~\"; echo $h $i $j $k; echo hi > ~/note; cat < ~/note; echo ~/n*; rm ~/note\n"
    "mv /home /h; cd /tmp; cd; pwd; mv /h /home; cd; pwd; cd /\n"
    "cat\n"
    "echo not run, but printed\n";

static const char expected_output[] =
    "one two three  \"four five 0 \" '6' \\n sev en abc \n"
    "a\nb\nc\n"
    "/s\n"
    "first\nsecond\n"
    "a\nc\nd\n"
    "-         13 c\n\n.:\n-         13 a\n-         13 c\nd          0 d\n"
    "a\nc\nd\nwith space\n.hidden\na\nc\nd\nwith space\n"
    "cat: missing: no such file or directory\nfirst\nsecond\n"
    "cat: missing: no such file or directory\n1\n"
    "sh: command not found: missing\n127\n0\n"
    "sh: /etc/motd: not a program that can be run\n126\n"
    "cd: missing: no such file or directory\ncd: /etc/motd: not a directory\n/s\n"
    "[9]\n139\n"
    "cp: a and a are the same file\ncp: a and ./../s/a are the same file\n"
    "cp: d: is a directory\ncp: none: not a directory\nfirst\nsecond\n"
    "a\nc\n-         13 a\n-         13 c\n\ne:\n"
    "mv: e to e/f: invalid argument\nmv: none to a: no such file or directory\na\n"
    "rmdir: a: not a directory\nrm: e: is a directory\nrmdir: e: directory not empty\n"
    "rm: e: no such file or directory\na\nc\n"
    "cat: none: no such file or directory\ncat: none: no such file or directory\n0\n"
    "-          0 empty\nsh: none: no such file or directory\n"
    "sh: unmatched \"\n"
    "sh: expected a command after ||\n"
    "sh: expected a command after &&\n"
    "sh: expected a command after &&\n"
    "sh: expected a command before ||\n"
    "sh: expected a command after ||\n"
    "sh: && and || cannot be used in the background\n"
    "sh: setting a variable has to be a command of its own\n"
    "sh: setting a variable has to be a command of its own\n"
    "sh: setting a variable has to be a command of its own\n"
    "sh: setting a variable has to be a command of its own\n"
    "sh: expected the name of a variable and } after ${\n"
    "sh: expected the name of a variable and } after ${\n"
    "sh: expected the name of a variable and } after ${\n"
    "sh: expected a command after |\n"
    "sh: expected a command after |\n"
    "sh: expected a command before |\n"
    "sh: expected a command before &\n"
    "sh: expected a file name after the redirection\n"
    "in a script\nfirst\nsecond\n7\n"
    "sh: none: no such file or directory\n127\n"
    "0\nusage: sleep seconds\n2\nxy\n"
    "one\n      1       7      23\n1\n"
    "first\nout\nrun\n      2       2      13 a\n      1       1       6 c\n"
    "      3       3      19 total\n"
    "sh: command not found: missing\nlast\n0\nsh: command not found: missing\n127\n"
    "cat: none: no such file or directory\n0\n"
    "sh: none: no such file or directory\n      0       0       0\nfirst\nno\n"
    "line 1\nline 2\n0\n0\n"
    "in a script\nfirst\nsecond\n7\n"
    "Files      ls [-a] [-l], cat, cp [-r], mv, rm [-f] [-r], touch, mkdir, rmdir, pwd\n"
    "sh: help can only be the start of a pipeline\nsh: cd cannot be used in a pipeline\n/s\n"
    "b\nc\nsh: command not found: missing\nsh: help cannot run in the background\n1\n"
    "fg: there are no jobs\n"
    "usage: kill %job...\nkill: %1: no such job\nkill: 0: no such process\n"
    "kill: x: no such process\nkill: 1000000: no such process\n1\n"
    "errors:\ncd: none: no such file or directory\nfg: there are no jobs\n"
    "kill: %1: no such job\nkill: 0: no such process\n"
    "exit: x: expected a number from 0 to 255\n"
    "usage: grep [-v] text [file...]\nusage: head [-n lines] [file...]\n2\n"
    "a:first\n      2       2      13\ngrep: none: no such file or directory\n2\n"
    "sh: /bin: is a directory\n126\n"
    "exit: 256: expected a number from 0 to 255\nexit: 1x: expected a number from 0 to 255\n255\n"
    "cp: t: is a directory\n2\n"
    "cp: t/u/t: cannot copy a directory into itself\n"
    "x:\nt\nu\nv\n\nx/t:\nu\nv\n\nt/u:\nt\nw\n\nt/u/t:\nu\nv\n\nt/u/t/u:\nw\n"
    "cp: a: not a directory\ncp: t and ./../s/t are the same file\n"
    "cp: x/a: is a directory\ncp: none: no such file or directory\n1\n"
    "x:\na\nt\n\nx/t:\nu\nv\n"
    "a\nt\nu\nv\na\nt\nu\nv\n"
    "usage: cp [-r] source... target\nusage: cp [-r] source... target\n"
    "cp: none: not a directory\n"
    "usage: mkfs [-f] [-n name] disk\nThis erases the disk. lsblk lists the disks.\n"
    "mkfs: none: no such device\n"
    "usage: mkfs [-f] [-n name] disk\nThis erases the disk. lsblk lists the disks.\n"
    "ls: /s: no such file or directory\n"
    "[z a b a.b a.c b d e q*r qxr\n.h\nd/ e/ d/x.c e/x.c ./e/y /w/b /w/d /w/e\n"
    "d/../b d//x.c e//x.c d/../b e/../b\n"
    "a b a.b a.c a b a.b a.c b [z a.b a b a.b a.c b\n"
    "q*r q*r q*r qxr a b a.b a.c q*r qxr\n"
    "* ? *.c [ [] a[b [] [!] [d/x.c] [a-z] [b]\n"
    "sh: no matches found: *.none\n1\nls: out: no such file or directory\n"
    "sh: no matches found: *.none\nsh: no matches found: *x*/\nsh: no matches found: b/*\n"
    "sh: a.?: more than one file matches\ntext\ntext\nmore\nsh: no matches found: none?\n"
    "/w/d\ncd: too many arguments\nhi\nq*r:text\nq*r:more\n"
    "1 2\na b a.b a\303\244b a\342\202\254b a\303\244b a b a.b a\342\202\254b\n"
    "sh: no matches found: a??b\n"
    "a.b\na.c\nx.c\n.h\n"
    "a\nb\ncat: none: no such file or directory\nc\nd\ncat: none: no such file or directory\n1\n"
    "cat: none: no such file or directory\ne 1\ncat: none: no such file or directory\nf 1\ng\nh\n"
    "i\nj\ncat: none: no such file or directory\n1\ncd: none: no such file or directory\n/v\n"
    "sh: command not found: missing\n127\nsh: no matches found: *.none\nk\nl\n/v\n/v\n"
    "cat: none: no such file or directory\nm\n5\n1 12 1 $a $a 11 1b $a . $ $$ $1 a$ $ 00\n1#b 1\n"
    "two  words two  words\nx  y\n0\nz\n*  ? > \"$a\" | \\\n* *x *x *x *x\n*\nx xx xx/x\nb=xx\n"
    "c=xx/x\na=xxxx\n--\nb=xx\nunset: 1: not the name of a variable\n"
    "unset: b=: not the name of a variable\n1\nusage: unset name...\nusage: set\n"
    "This lists the variables. name=value sets one.\n2\ncat: none: no such file or directory\n"
    "0 1\ncat: none: no such file or directory\n21\nn\nsh: : no such file or directory\n"
    "      0       0       0 echo\n$e\nr r_a1 r-\nsh: command not found: 1a=s\n"
    "sh: command not found: a-b=s\nsh: command not found: a\nsh: command not found: a=s\na=r b=\n"
    "      1       1    4097\n      1       1    8193\n"
    "sh: the values of the variables are too long\n1\nsh: no room for more variables\nt\nu\n"
    "      1       1    4097\nv\n"
    "/home\n/home\n/home /home/a ~ ~ ~ a~ ~a ~/a x=~ /home\n/home\nsh: no matches found: ~*\n"
    "/home /home/b a~ ~\nhi\n/home/note\n"
    "/\n/home\n"
    "echo not run, but printed\n";

/* "jobs" looks for programs that have exited. If one of those is in its own pipeline, the shell
 * still has to notice, and not wait for the one in the background, which never exits. */
static void test_jobs_in_pipeline(void)
{
    /* The shell cannot report the missing command, and so not go on to "jobs", as long as its error
     * output is a full pipe. By then "hello" has exited. */
    int errors[2];
    CHECK(pipe(errors) == 0);
    const size_t pipe_size = 16384;
    CHECK(write(errors[1], scratch, pipe_size) == (int64_t)pipe_size);
    create("/script", "/bin/usertest busy sleep &\njobs | hello | missing\n");
    char *const argv[] = { "sh", "/script", NULL };
    const int fds[3] = { STDIN, STDOUT, errors[1] };
    int status, pid = spawn_in_group("/bin/sh", argv, fds, GROUP_NEW);
    CHECK(pid > 0 && close(errors[1]) == 0);
    sleep(100);
    CHECK(try_wait(pid, &status) == 0);
    read_all(errors[0], scratch, pipe_size);

    for (uint64_t start = uptime(); try_wait(pid, &status) == 0; sleep(5))
        CHECK(uptime() - start < 10000);
    CHECK(status == 127);
    await_end(pid);
    CHECK(close(errors[0]) == 0 && remove("/script") == 0);
}

static bool has_contents(const char *path, const char *contents)
{
    char found[64];
    int fd = open(path, O_RDONLY);
    int64_t count = read(fd, found, sizeof(found));
    close(fd);
    return count == (int64_t)strlen(contents) && memcmp(found, contents, (size_t)count) == 0;
}

/* Wildcards can fill all the room that a program has for its arguments, and if that is not enough,
 * it does not run. */
static void test_many_matches(void)
{
    char name[FULL_ARGUMENT_SIZE];
    CHECK(mkdir("/many") == 0 && chdir("/many") == 0);
    for (int i = MAX_ARGUMENTS - 1; i > 0; i--) { /* one less, as "echo" is an argument too */
        make_full_argument(name, i);
        create(name, "");
    }
    create("/script", "cd /many; echo * > /names\n"
                      "touch more; echo * 2> /errors; echo $? >> /errors; rm more\n"
                      "rm *; cd /; rmdir many\n");
    char *const argv[] = { "sh", "/script", NULL };
    CHECK(finish(spawn("/bin/sh", argv, NULL)) == 0);

    int fd = open("/names", O_RDONLY);
    CHECK(fd >= 0);
    for (int i = 1; i < MAX_ARGUMENTS; i++) {
        char found[FULL_ARGUMENT_SIZE];
        read_all(fd, found, sizeof(found));
        CHECK(found[sizeof(found) - 1] == (i < MAX_ARGUMENTS - 1 ? ' ' : '\n'));
        found[sizeof(found) - 1] = '\0';
        make_full_argument(name, i);
        CHECK(strcmp(found, name) == 0);
    }
    CHECK(read(fd, name, 1) == 0 && close(fd) == 0);
    CHECK(has_contents("/errors", "sh: echo: argument list too long\n126\n"));
    CHECK(chdir("/") == 0 && remove("/script") == 0);
    CHECK(remove("/names") == 0 && remove("/errors") == 0);
}

static int start_rm(const char *path)
{
    char *const argv[] = { "rm", "-r", (char *)path, NULL };
    return spawn_in_group("/bin/rm", argv, NULL, GROUP_NEW);
}

/* "rm -r" must not depend on the length of any path, and never leave just a part behind. */
static void test_remove_tree(void)
{
    struct file_status status;
    char name[NAME_MAX + 1] = "", path[PATH_MAX] = "/outer/";
    memset(name, 'n', NAME_MAX);

    /* A tree three times as deep as a path can go, so it is built from the inside out. */
    CHECK(mkdir("/tree") == 0);
    memcpy(path + strlen(path), name, sizeof(name));
    for (int i = 0; i < 3 * PATH_MAX / NAME_MAX; i++) {
        CHECK(mkdir("/outer") == 0 && rename("/tree", path) == 0);
        CHECK(rename("/outer", "/tree") == 0);
    }
    CHECK(remove("/tree") == -ENOTEMPTY);
    CHECK(system_call(SYS_REMOVE, (uint64_t)"/tree", 2, 0, 0) == -EINVAL);
    CHECK(finish(start_rm("/tree")) == 0 && stat("/tree", &status) == -ENOENT);

    /* A directory whose own path leaves no room for the names in it. */
    CHECK(mkdir("/tree") == 0 && chdir("/tree") == 0);
    int error;
    do
        error = mkdir(name);
    while (!error && !(error = chdir(name)));
    CHECK(error == -ENAMETOOLONG && getcwd(path, sizeof(path)) + NAME_MAX >= PATH_MAX);
    CHECK(chdir("/") == 0);
    CHECK(finish(start_rm(path)) == 0 && stat(path, &status) == -ENOENT);
    CHECK(finish(start_rm("/tree")) == 0 && stat("/tree", &status) == -ENOENT);

    /* Kill it at different times: either nothing has happened yet, or everything is gone. There
     * are so many files that removing them one by one would take several time slices. */
    enum { FILES = 6000, DIRECTORIES = 60 };
    for (uint64_t delay = 0; delay < 3; delay++) {
        CHECK(mkdir("/tree") == 0);
        for (int i = 0; i < DIRECTORIES; i++) {
            snprintf(path, sizeof(path), "/tree/%d", i);
            CHECK(mkdir(path) == 0);
        }
        for (int i = 0; i < FILES; i++) {
            snprintf(path, sizeof(path), "/tree/%d/%d", i % DIRECTORIES, i);
            create(path, "");
        }
        int pid = start_rm("/tree");
        sleep(delay);
        kill(pid);
        finish(pid);

        if (stat("/tree", &status) == -ENOENT)
            continue;
        for (int i = 0; i < FILES; i++) {
            snprintf(path, sizeof(path), "/tree/%d/%d", i % DIRECTORIES, i);
            CHECK(stat(path, &status) == 0);
        }
        CHECK(remove_tree("/tree") == 0);
    }
}

static int run_cp(const char *source, const char *target, int errors)
{
    char *const argv[] = { "cp", "-r", (char *)source, (char *)target, NULL };
    const int fds[3] = { STDIN, STDOUT, errors };
    return finish(spawn("/bin/cp", argv, fds));
}

static void test_copy_tree(void)
{
    static char path[PATH_MAX], text[32];
    struct file_status status;
    enum { LEVELS = 24, FILES = 40 };

    /* On every level there are files, then the way down, and more files after it, so "cp" has to
     * find its place again on the way back. */
    CHECK(mkdir("/tree") == 0);
    size_t length = (size_t)snprintf(path, sizeof(path), "/tree");
    for (int level = 0; level < LEVELS; level++) {
        for (int i = 0; i <= FILES; i++) {
            if (i == FILES / 2) {
                snprintf(path + length, sizeof(path) - length, "/down");
                CHECK(mkdir(path) == 0);
                continue;
            }
            snprintf(path + length, sizeof(path) - length, "/%d", i);
            snprintf(text, sizeof(text), "%d in %d", i, level);
            create(path, text);
        }
        length += (size_t)snprintf(path + length, sizeof(path) - length, "/down");
    }
    for (int round = 0; round < 2; round++) { /* the second one goes over what is there */
        CHECK(run_cp("/tree/.", round == 0 ? "/copy" : "/copy/..//copy/", STDERR) == 0);
        length = (size_t)snprintf(path, sizeof(path), "/copy");
        for (int level = 0; level < LEVELS; level++) {
            int count = 0, fd = open(path, O_RDONLY);
            struct directory_entry entry;
            while (read_directory(fd, &entry) == 1)
                count++;
            CHECK(close(fd) == 0 && count == FILES + 1);
            for (int i = 0; i <= FILES; i++) {
                if (i == FILES / 2)
                    continue;
                snprintf(path + length, sizeof(path) - length, "/%d", i);
                snprintf(text, sizeof(text), "%d in %d", i, level);
                CHECK(has_contents(path, text));
            }
            length += (size_t)snprintf(path + length, sizeof(path) - length, "/down");
        }
        path[length] = '\0';
        CHECK(stat(path, &status) == 0 && status.type == INODE_DIRECTORY);
    }
    CHECK(remove_tree("/copy") == 0 && remove_tree("/tree") == 0);

    /* When a path gets too long, everything else is still copied. Here that only happens to the
     * innermost file, and only because the target has a longer name than the source. */
    enum { NAME_LENGTH = 200, DEPTH = 5 };
    char name[NAME_LENGTH + 1];
    memset(name, 'n', NAME_LENGTH);
    name[NAME_LENGTH] = '\0';
    CHECK(mkdir("/tree") == 0 && chdir("/tree") == 0);
    for (int i = 0; i < DEPTH; i++) {
        create("file", "text");
        CHECK(mkdir(name) == 0 && chdir(name) == 0);
    }
    create("file", "text");
    CHECK(chdir("/") == 0);
    int errors = open("/errors", O_WRONLY | O_CREAT);
    CHECK(errors >= 0 && run_cp("/tree", "/a longer name", errors) == 1 && close(errors) == 0);
    CHECK(stat("/errors", &status) == 0 && status.size > PATH_MAX - NAME_LENGTH);
    CHECK(remove("/errors") == 0 && chdir("/a longer name") == 0);
    for (int i = 0; i < DEPTH; i++)
        CHECK(has_contents("file", "text") && chdir(name) == 0);
    CHECK(remove("file") == -ENOENT && chdir("/") == 0);
    CHECK(remove_tree("/a longer name") == 0 && remove_tree("/tree") == 0);
}

static void test_shell(void)
{
    create("/script", script);
    int input = open("/script", O_RDONLY), output = open("/output", O_WRONLY | O_CREAT);
    CHECK(input >= 0 && output >= 0);
    char *const argv[] = { "sh", NULL };
    const int fds[3] = { input, output, output };
    int status = finish(spawn("/bin/sh", argv, fds));
    close(input);
    close(output);

    static char found[8192];
    input = open("/output", O_RDONLY);
    int64_t length = read(input, found, sizeof(found) - 1);
    close(input);
    CHECK(length >= 0);
    found[length] = '\0';
    if (strcmp(found, expected_output) != 0) {
        int same = 0;
        while (found[same] && found[same] == expected_output[same])
            same++;
        printf("usertest: the output of the shell differs at %d, where it is:\n%s\n", same,
               found + same);
        exit(1);
    }
    CHECK(status == 0 && remove("/script") == 0 && remove("/output") == 0);
    test_jobs_in_pipeline();
    test_many_matches();
    test_remove_tree();
    test_copy_tree();
    printf("usertest: shell ok\n");
}

/* --- The network ----------------------------------------------------------- */

#define NETWORK_PORT 2000

static struct network_address here(uint32_t port)
{
    return (struct network_address){ ADDRESS_LOOPBACK, port };
}

static int open_listener(void)
{
    int listener = open_socket(SOCKET_TCP);
    struct network_address local = here(NETWORK_PORT);
    CHECK(listener >= 0 && bind_socket(listener, &local) == 0 && listen_socket(listener, 2) == 0);
    return listener;
}

/* Wait for a connection that never comes. */
static int accept_nobody(void)
{
    accept_socket(open_listener(), NULL);
    return 1;
}

static void test_network_errors(void)
{
    struct network_address remote = here(NETWORK_PORT), wrong = here(65536);
    struct network_settings settings = { .mode = NETWORK_OFF };
    struct network_info info;
    int fds[2], fd = open_socket(SOCKET_UDP);
    char byte = 'x';
    CHECK(fd >= 0 && pipe(fds) == 0);
    CHECK(open_socket((enum socket_type)99) == -EINVAL);
    CHECK(connect_socket(fds[0], &remote) == -ENOTSOCK && listen_socket(99, 1) == -EBADF);
    CHECK(connect_socket(fd, UNMAPPED) == -EFAULT && bind_socket(fd, KERNEL_ADDRESS) == -EFAULT);
    CHECK(connect_socket(fd, &wrong) == -EINVAL && send_to(fd, &byte, 1, &wrong) == -EINVAL);
    CHECK(send_to(fd, KERNEL_ADDRESS, 1, &remote) == -EFAULT);
    CHECK(send_to(fd, &byte, 1, NULL) == -EDESTADDRREQ);
    CHECK(receive_from(fd, KERNEL_ADDRESS, 1, NULL) == -EFAULT);
    CHECK(receive_from(fd, &byte, 1, UNMAPPED) == -EFAULT);
    CHECK(accept_socket(fd, KERNEL_ADDRESS) == -EFAULT && shutdown_socket(fd) == -EOPNOTSUPP);
    CHECK(socket_info(0, KERNEL_ADDRESS) == -EFAULT && socket_info(9999, UNMAPPED) == 0);
    CHECK(network_info(0, &info) == 1 && strcmp(info.name, "lo") == 0);
    CHECK(info.settings.address == ADDRESS_LOOPBACK && network_info(0, UNMAPPED) == -EFAULT);
    CHECK(configure_network("lo", &settings) == -EPERM);
    CHECK(configure_network("none", &settings) == -ENODEV);
    CHECK(close(fd) == 0 && close(fds[0]) == 0 && close(fds[1]) == 0);
}

static void test_network_names(void)
{
    uint32_t number = 0;
    CHECK(parse_address("10.0.2.15", &number) && number == 0x0A00020F);
    CHECK(parse_address("255.255.255.255", &number) && number == ADDRESS_BROADCAST);
    CHECK(!parse_address("10.0.2", &number) && !parse_address("10.0.2.256", &number) &&
          !parse_address("10.0.2.1.", &number) && !parse_address("", &number));
    CHECK(find_address("localhost", &number) == 0 && number == ADDRESS_LOOPBACK);
    CHECK(find_address("two..dots", &number) == -ENOENT);
}

/* The examples of the standard for addresses (RFC 3986, section 5.4), and some other cases. */
static void test_addresses(void)
{
    static const char *const cases[][2] = {
        { "g", "http://a/b/c/g" }, { "./g/", "http://a/b/c/g/" }, { "/g", "http://a/g" },
        { "//g", "http://g/" }, { "?y", "http://a/b/c/d;p?y" }, { "g?y#s", "http://a/b/c/g?y#s" },
        { "#s", "http://a/b/c/d;p?q#s" }, { "", "http://a/b/c/d;p?q" }, { ".", "http://a/b/c/" },
        { "../..", "http://a/" }, { "../../../g", "http://a/g" }, { "g/../h", "http://a/b/c/h" },
        { "g;x=1/../y", "http://a/b/c/y" }, { "g?y/../x", "http://a/b/c/g?y/../x" },
        { "https://b.c", "https://b.c/" }, { " a b ", "http://a/b/c/a%20b" },
        { "file:/x/../y", "file:///y" }, { "file:", "file:///" }, { "mailto:a@b", "mailto:a@b" },
    };
    char result[URL_SIZE], text[] = "a%20b%2F%zz";
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        CHECK(url_resolve("http://a/b/c/d;p?q", cases[i][0], result));
        CHECK(strcmp(result, cases[i][1]) == 0);
    }
    CHECK(!url_resolve(NULL, "g", result) && !url_resolve("http://a/b", "http:g", result) &&
          !url_resolve(NULL, "https:/g", result));
    CHECK(url_has_scheme("HTTPS://a", "https") && !url_has_scheme("https:/a", "http"));
    url_decode(text);
    CHECK(strcmp(text, "a b/%zz") == 0);
}

static void test_network(void)
{
    test_addresses();
    test_network_errors();
    test_network_names();

    /* Only the side with a connection to accept is ready. */
    int listener = open_listener(), client = open_socket(SOCKET_TCP);
    struct network_address remote = here(NETWORK_PORT);
    uint64_t ready;
    CHECK(wait_files(&listener, 1, &ready, 0) == 0);
    CHECK(connect_socket(client, &remote) == 0 && wait_files(&listener, 1, &ready, 1000) == 1);
    int server = accept_socket(listener, &remote);
    CHECK(server >= 0 && remote.address == ADDRESS_LOOPBACK && remote.port != NETWORK_PORT);
    CHECK(close(listener) == 0);

    char text[8];
    CHECK(wait_files(&server, 1, &ready, 0) == 0);
    CHECK(write(client, "hello", 5) == 5 && wait_files(&server, 1, &ready, 1000) == 1);
    CHECK(read(server, text, 2) == 2 && read(server, text + 2, 6) == 3);
    CHECK(memcmp(text, "hello", 5) == 0);
    /* What is not read aborts the connection, so that nothing of it stays for a while. */
    CHECK(write(client, "bye", 3) == 3 && wait_files(&server, 1, &ready, 1000) == 1);
    CHECK(close(server) == 0 && read(client, text, 1) == -ECONNRESET && close(client) == 0);

    int pid = start("accept-nobody", NULL);
    sleep(50);
    CHECK(kill_process(pid) == 0 && finish(pid) == STATUS_KILLED);
    CHECK(close(open_listener()) == 0); /* the port is free again */
    printf("usertest: network ok\n");
}

/* --- Encryption ------------------------------------------------------------ */

static void test_random_bytes(void)
{
    uint8_t a[MAX_RANDOM], b[MAX_RANDOM];
    int bits = 0;
    CHECK(random_bytes(a, sizeof(a)) == 0 && random_bytes(b, sizeof(b)) == 0);
    CHECK(memcmp(a, b, sizeof(a)) != 0 && memcmp(a, a + 32, 32) != 0);
    for (size_t i = 0; i < 8 * sizeof(a); i++)
        bits += a[i / 8] >> i % 8 & 1;
    CHECK(bits > 800 && bits < 1248); /* 1024 would be the average */
    CHECK(random_bytes(a, 0) == 0 && random_bytes(a, MAX_RANDOM + 1) == -EINVAL);
    CHECK(random_bytes(UNMAPPED, 1) == -EFAULT && random_bytes(KERNEL_ADDRESS, 1) == -EFAULT);
}

static void test_ciphers(void)
{
    static const char text[] = "A text that is a bit longer than one block o"
                               "f the ciphers, which have 16 or 64 bytes.";
    static const uint8_t tags[][CIPHER_TAG_SIZE] = {
        [CIPHER_CHACHA20_POLY1305] = {
            0xA4, 0xE5, 0xF2, 0xFB, 0x6C, 0x85, 0xE1, 0x41, 0x33, 0x8B, 0x6D, 0x55, 0x92, 0xD4,
            0xBA, 0x18,
        },
        [CIPHER_AES128_GCM] = {
            0x1A, 0xAB, 0x1A, 0x35, 0xA3, 0xE5, 0x1A, 0x1F, 0x80, 0xD9, 0x66, 0x0C, 0x15, 0x9A,
            0xE8, 0x88,
        },
    };
    uint8_t key[CIPHER_MAX_KEY], nonce[CIPHER_NONCE_SIZE], data[sizeof(text) - 1];
    uint8_t tag[CIPHER_TAG_SIZE];
    for (int i = 0; i < CIPHER_MAX_KEY; i++)
        key[i] = (uint8_t)i;
    for (int i = 0; i < CIPHER_NONCE_SIZE; i++)
        nonce[i] = (uint8_t)(100 + i);
    for (enum cipher_kind i = CIPHER_CHACHA20_POLY1305; i <= CIPHER_AES128_GCM; i++) {
        static struct cipher cipher;
        memcpy(data, text, sizeof(data));
        cipher_init(&cipher, i, key);
        cipher_seal(&cipher, nonce, "extra", 5, data, sizeof(data), tag);
        CHECK(memcmp(tag, tags[i], sizeof(tag)) == 0 && memcmp(data, text, sizeof(data)) != 0);
        CHECK(!cipher_open(&cipher, nonce, "Extra", 5, data, sizeof(data), tag));
        CHECK(cipher_open(&cipher, nonce, "extra", 5, data, sizeof(data), tag));
        CHECK(memcmp(data, text, sizeof(data)) == 0);
    }
}

/* The example of RFC 7748. */
static void test_common_secret(void)
{
    static const uint8_t private_key[X25519_SIZE] = {
        0x77, 0x07, 0x6D, 0x0A, 0x73, 0x18, 0xA5, 0x7D, 0x3C, 0x16, 0xC1, 0x72, 0x51, 0xB2, 0x66,
        0x45, 0xDF, 0x4C, 0x2F, 0x87, 0xEB, 0xC0, 0x99, 0x2A, 0xB1, 0x77, 0xFB, 0xA5, 0x1D, 0xB9,
        0x2C, 0x2A,
    };
    static const uint8_t other_key[X25519_SIZE] = {
        0xDE, 0x9E, 0xDB, 0x7D, 0x7B, 0x7D, 0xC1, 0xB4, 0xD3, 0x5B, 0x61, 0xC2, 0xEC, 0xE4, 0x35,
        0x37, 0x3F, 0x83, 0x43, 0xC8, 0x5B, 0x78, 0x67, 0x4D, 0xAD, 0xFC, 0x7E, 0x14, 0x6F, 0x88,
        0x2B, 0x4F,
    };
    static const uint8_t expected[X25519_SIZE] = {
        0x4A, 0x5D, 0x9D, 0x5B, 0xA4, 0xCE, 0x2D, 0xE1, 0x72, 0x8E, 0x3B, 0xF4, 0x80, 0x35, 0x0F,
        0x25, 0xE0, 0x7E, 0x21, 0xC9, 0x47, 0xD1, 0x9E, 0x33, 0x76, 0xF0, 0x9B, 0x3C, 0x1E, 0x16,
        0x17, 0x42,
    };
    static const uint8_t zero[X25519_SIZE];
    uint8_t secret[X25519_SIZE];
    CHECK(x25519(private_key, other_key, secret));
    CHECK(memcmp(secret, expected, sizeof(secret)) == 0);
    CHECK(!x25519(private_key, zero, secret));
}

/* The certificates that come with the system are signed with their own keys. */
static void test_certificates(void)
{
    struct trusted trusted;
    int checked[KEY_P384 + 1] = { 0 };
    CHECK(trusted_read(&trusted) && trusted.count > 100);
    for (int i = 0; i < trusted.count; i++) {
        const struct certificate *certificate = &trusted.list[i];
        struct span part = certificate->signed_part;
        CHECK(certificate->has_key);
        if (certificate->scheme == SIGNATURE_NONE) /* some are very old */
            continue;
        CHECK(signature_is_valid(&certificate->key, certificate->scheme, part.data, part.size,
                                 certificate->signature));
        CHECK(!signature_is_valid(&certificate->key, certificate->scheme, part.data,
                                  part.size - 1, certificate->signature));
        checked[certificate->key.kind]++;
    }
    CHECK(checked[KEY_RSA] > 40 && checked[KEY_P256] > 0 && checked[KEY_P384] > 20);
    trusted_free(&trusted);
}

static void test_encryption(void)
{
    test_random_bytes();
    test_ciphers();
    test_common_secret();
    test_certificates();
    printf("usertest: encryption ok\n");
}

static int read_number(const char *text)
{
    int value = 0;
    while (*text)
        value = value * 10 + *text++ - '0';
    return value;
}

int main(int argc, char **argv)
{
    bool was_clear = fpu_is_clear();
    if (argc > 1) {
        const char *mode = argv[1], *argument = argc > 2 ? argv[2] : "";
        if (strcmp(mode, "clear-fpu") == 0)
            return was_clear ? 0 : 1;
        if (strcmp(mode, "arguments") == 0)
            return check_arguments(argc, argv);
        if (strcmp(mode, "full-arguments!") == 0)
            return check_full_arguments(argc, argv);
        if (strcmp(mode, "misbehave") == 0)
            return misbehave(argument);
        if (strcmp(mode, "isolation") == 0)
            return check_isolation(argument);
        if (strcmp(mode, "flags") == 0)
            return keep_flags_set();
        if (strcmp(mode, "print") == 0) {
            char directory[PATH_MAX];
            getcwd(directory, sizeof(directory));
            printf("%s in %s", argument, directory);
            return 0;
        }
        if (strcmp(mode, "busy") == 0)
            return be_busy(argument);
        if (strcmp(mode, "start-many") == 0)
            return start_many();
        if (strcmp(mode, "print-late") == 0) {
            sleep(1000);
            printf("still here");
            return 0;
        }
        if (strcmp(mode, "fill") == 0)
            return fill();
        if (strcmp(mode, "write-pattern") == 0)
            return write_pattern();
        if (strcmp(mode, "read-pattern") == 0)
            return read_pattern();
        if (strcmp(mode, "records") == 0)
            return write_records(argument[0]);
        if (strcmp(mode, "lines") == 0) {
            for (int i = 1;; i++)
                printf("line %d\n", i);
        }
        if (strcmp(mode, "answer-message") == 0)
            return answer_message();
        if (strcmp(mode, "send-messages") == 0)
            return send_messages();
        if (strcmp(mode, "take-console") == 0)
            return try_to_take_console();
        if (strcmp(mode, "pass-on") == 0)
            return pass_on();
        if (strcmp(mode, "read-typed") == 0)
            return read_typed(argument);
        if (strcmp(mode, "exit-after") == 0) {
            sleep((uint64_t)read_number(argument));
            return read_number(argument);
        }
        if (strcmp(mode, "play") == 0)
            return play_for_ever();
        if (strcmp(mode, "draw") == 0)
            return draw_for_ever();
        if (strcmp(mode, "accept-nobody") == 0)
            return accept_nobody();
        if (strcmp(mode, "orphans") == 0) {
            start("exit-after", "0");
            start("exit-after", "50");
            sleep(10);
            return 7;
        }
        return 1;
    }

    if (!in_foreground()) {
        printf("usertest: this has to run in the foreground\n");
        return 1;
    }
    CHECK(chdir("/") == 0); /* flags_survive() expects it */
    test_arguments();
    test_pointers();
    test_faults();
    test_isolation();
    test_flags();
    test_files();
    test_bad_programs();
    test_wait();
    test_versions();
    test_rename();
    test_kill();
    test_directory_in_use();
    test_groups();
    test_process_info();
    test_pipes();
    test_memory();
    test_console();
    test_terminals();
    test_display();
    test_time();
    test_sound();
    test_graphics();
    test_network();
    test_encryption();
    test_shell();
    return 0;
}
