#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/console.h"
#include "abi/disk.h"
#include "abi/display.h"
#include "abi/errno.h"
#include "abi/network.h"
#include "abi/process.h"
#include "abi/syscall.h"
#include "abi/terminal.h"
#include "abi/time.h"
#include "arch/x86_64/power.h"
#include "arch/x86_64/smp.h"
#include "arch/x86_64/timer.h"
#include "arch/x86_64/usermode.h"
#include "drivers/ata.h"
#include "drivers/block.h"
#include "drivers/console.h"
#include "drivers/display.h"
#include "drivers/gpu.h"
#include "drivers/nvme.h"
#include "drivers/rtc.h"
#include "drivers/screen.h"
#include "drivers/sound.h"
#include "fs/format.h"
#include "fs/mount.h"
#include "fs/pipe.h"
#include "fs/vfs.h"
#include "kernel/random.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/memory.h"
#include "mm/pmm.h"
#include "mm/usercopy.h"
#include "net/dhcp.h"
#include "net/interface.h"
#include "net/ip.h"
#include "net/socket.h"
#include "proc/process.h"
#include "proc/thread.h"

/*
 * System calls. Everything that comes from the program is suspect. User addresses have the
 * type uint64_t here, so that dereferencing one by accident does not compile.
 */

#define MAX_SLEEP (1ul << 40) /* milliseconds */

/* --- Paths ----------------------------------------------------------------- */

/* Copy a path and make it absolute. Returns 0 and a string to be freed, or an error. */
static int get_path(uint64_t user_path, char **result)
{
    const char *directory = process_current()->working_directory;
    size_t directory_length = strlen(directory);
    char *path = kmalloc(directory_length + 1 + PATH_MAX);
    if (!path)
        return -ENOMEM;

    char *relative = path + directory_length + 1;
    int64_t length = copy_string_from_user(relative, user_path, PATH_MAX);
    if (length <= 0) {
        kfree(path);
        return length < 0 ? (int)length : -ENOENT;
    }
    if (relative[0] == '/') {
        memmove(path, relative, (size_t)length + 1);
    } else {
        memcpy(path, directory, directory_length);
        path[directory_length] = '/';
    }
    *result = path;
    return 0;
}

/* Resolve "." and ".." and drop superfluous slashes in an absolute path, in place. As there
 * are no symbolic links, this does not change what it means. */
static void normalise_path(char *path)
{
    char *end = path; /* of the result so far, which has no trailing slash */
    const char *next = path;
    while (*next) {
        while (*next == '/')
            next++;
        size_t length = 0;
        while (next[length] && next[length] != '/')
            length++;
        if (length == 2 && next[0] == '.' && next[1] == '.') {
            while (end > path && *--end != '/')
                ;
        } else if (length > 0 && !(length == 1 && next[0] == '.')) {
            *end++ = '/';
            memmove(end, next, length);
            end += length;
        }
        next += length;
    }
    if (end == path)
        *end++ = '/';
    *end = '\0';
}

/* --- Files ----------------------------------------------------------------- */

static struct file *get_file(uint64_t fd)
{
    return fd < MAX_OPEN_FILES ? process_current()->files[fd] : NULL;
}

/* The first free file descriptor from `fd` on, or -EMFILE. */
static int find_free_fd(int fd)
{
    while (fd < MAX_OPEN_FILES && process_current()->files[fd])
        fd++;
    return fd < MAX_OPEN_FILES ? fd : -EMFILE;
}

static int64_t sys_open(uint64_t user_path, uint64_t flags)
{
    int fd = find_free_fd(0);
    if (fd < 0)
        return fd;

    char *path;
    int error = get_path(user_path, &path);
    if (error)
        return error;
    error = vfs_open(path, (int)flags, &process_current()->files[fd]);
    kfree(path);
    return error ? error : fd;
}

static int64_t sys_close(uint64_t fd)
{
    struct file *file = get_file(fd);
    if (!file)
        return -EBADF;
    process_current()->files[fd] = NULL;
    vfs_close(file);
    return 0;
}

static int64_t sys_pipe(uint64_t user_fds)
{
    int fds[2];
    fds[0] = find_free_fd(0);
    fds[1] = fds[0] < 0 ? fds[0] : find_free_fd(fds[0] + 1);
    if (fds[1] < 0)
        return fds[1];

    struct file *read_end, *write_end;
    int error = pipe_open(&read_end, &write_end);
    if (error)
        return error;
    if (!copy_to_user(user_fds, fds, sizeof(fds))) {
        vfs_close(read_end);
        vfs_close(write_end);
        return -EFAULT;
    }
    process_current()->files[fds[0]] = read_end;
    process_current()->files[fds[1]] = write_end;
    return 0;
}

static int64_t sys_read(uint64_t fd, uint64_t user_buffer, uint64_t count)
{
    struct file *file = get_file(fd);
    if (!file)
        return -EBADF;
    if (count > MAX_TRANSFER)
        count = MAX_TRANSFER;
    /* Check first, because data read from a file cannot be put back. */
    if (!user_range_valid(user_buffer, count, true))
        return -EFAULT;

    void *buffer = kmalloc(count);
    if (!buffer)
        return -ENOMEM;
    int64_t result = vfs_read(file, buffer, count);
    if (result > 0 && !copy_to_user(user_buffer, buffer, (size_t)result))
        result = -EFAULT;
    kfree(buffer);
    return result;
}

static int64_t sys_write(uint64_t fd, uint64_t user_buffer, uint64_t count)
{
    struct file *file = get_file(fd);
    if (!file)
        return -EBADF;
    if (count > MAX_TRANSFER)
        count = MAX_TRANSFER;

    void *buffer = kmalloc(count);
    if (!buffer)
        return -ENOMEM;
    int64_t result = -EFAULT;
    if (copy_from_user(buffer, user_buffer, count))
        result = vfs_write(file, buffer, count);
    kfree(buffer);
    return result;
}

/* The timer tick at which a timeout is over, which is never if it is negative. */
static uint64_t tick_after(int64_t timeout)
{
    return timeout == 0 ? 0
         : timeout < 0 || timeout > (int64_t)MAX_SLEEP ? UINT64_MAX
         : timer_ticks_after((uint64_t)timeout);
}

static int64_t sys_wait_files(uint64_t user_fds, uint64_t count, uint64_t user_ready,
                              uint64_t timeout)
{
    int fds[MAX_WAIT_FILES];
    struct file *files[MAX_WAIT_FILES];
    if (count > MAX_WAIT_FILES)
        return -EINVAL;
    if (!copy_from_user(fds, user_fds, count * sizeof(fds[0])))
        return -EFAULT;
    for (uint64_t i = 0; i < count; i++) {
        files[i] = get_file((uint64_t)fds[i]);
        if (!files[i])
            return -EBADF;
    }
    uint64_t ready;
    int result = vfs_wait(files, (int)count, tick_after((int64_t)timeout), &ready);
    if (result >= 0 && !copy_to_user(user_ready, &ready, sizeof(ready)))
        return -EFAULT;
    return result;
}

static int64_t sys_read_directory(uint64_t fd, uint64_t user_entry)
{
    struct file *file = get_file(fd);
    if (!file)
        return -EBADF;
    struct directory_entry entry;
    if (!user_range_valid(user_entry, sizeof(entry), true))
        return -EFAULT;
    memset(&entry, 0, sizeof(entry)); /* the program gets to see all of it */
    int result = vfs_read_directory(file, &entry);
    if (result == 1 && !copy_to_user(user_entry, &entry, sizeof(entry)))
        return -EFAULT;
    return result;
}

static int64_t sys_mkdir(uint64_t user_path)
{
    char *path;
    int error = get_path(user_path, &path);
    if (error)
        return error;
    error = vfs_mkdir(path);
    kfree(path);
    return error;
}

static int64_t sys_remove(uint64_t user_path, uint64_t flags)
{
    if (flags & ~(uint64_t)REMOVE_TREE)
        return -EINVAL;
    char *path;
    int error = get_path(user_path, &path);
    if (error)
        return error;
    error = flags & REMOVE_TREE ? vfs_remove_tree(path) : vfs_remove(path);
    kfree(path);
    return error;
}

static int64_t sys_rename(uint64_t user_old_path, uint64_t user_new_path)
{
    char *old_path, *new_path;
    int error = get_path(user_old_path, &old_path);
    if (error)
        return error;
    error = get_path(user_new_path, &new_path);
    if (!error) {
        error = vfs_rename(old_path, new_path);
        kfree(new_path);
    }
    kfree(old_path);
    return error;
}

static int64_t sys_stat(uint64_t user_path, uint64_t user_status)
{
    char *path;
    int error = get_path(user_path, &path);
    if (error)
        return error;
    struct file_status status;
    memset(&status, 0, sizeof(status)); /* the program gets to see all of it */
    error = vfs_stat(path, &status);
    kfree(path);
    if (!error && !copy_to_user(user_status, &status, sizeof(status)))
        return -EFAULT;
    return error;
}

static int64_t sys_chdir(uint64_t user_path)
{
    char *path;
    int error = get_path(user_path, &path);
    if (error)
        return error;

    struct file *directory;
    error = vfs_open(path, O_RDONLY, &directory);
    if (error) {
        kfree(path);
        return error;
    }
    normalise_path(path);
    if (directory->inode->type != INODE_DIRECTORY)
        error = -ENOTDIR;
    else if (strlen(path) >= PATH_MAX)
        error = -ENAMETOOLONG;
    if (error) {
        vfs_close(directory);
        kfree(path);
        return error;
    }
    struct process *process = process_current();
    vfs_close(process->directory);
    kfree(process->working_directory);
    process->directory = directory;
    process->working_directory = path;
    return 0;
}

static int64_t sys_getcwd(uint64_t user_buffer, uint64_t size)
{
    const char *path = process_current()->working_directory;
    size_t length = strlen(path);
    if (length >= size)
        return -ENAMETOOLONG;
    return copy_to_user(user_buffer, path, length + 1) ? (int64_t)length : -EFAULT;
}

/* --- Disks ----------------------------------------------------------------- */

static int64_t sys_disk_info(uint64_t index, uint64_t user_info)
{
    struct disk_info *info = kmalloc(sizeof(*info));
    if (!info)
        return -ENOMEM;
    int result = mount_get_disk((unsigned)index, info);
    if (result == 1 && !copy_to_user(user_info, info, sizeof(*info)))
        result = -EFAULT;
    kfree(info);
    return result;
}

/* The same as get_path(), but always gives the same path for the same directory. */
static int get_normalised_path(uint64_t user_path, char **result)
{
    int error = get_path(user_path, result);
    if (!error)
        normalise_path(*result);
    return error;
}

static int get_disk_name(uint64_t user_disk, char disk[DISK_NAME_SIZE])
{
    int64_t length = copy_string_from_user(disk, user_disk, DISK_NAME_SIZE);
    if (length < 0)
        return length == -ENAMETOOLONG ? -ENODEV : (int)length;
    return 0;
}

static int64_t sys_mount(uint64_t user_disk, uint64_t user_path, uint64_t flags)
{
    char disk[DISK_NAME_SIZE];
    int error = get_disk_name(user_disk, disk);
    if (error)
        return error;
    char *path;
    error = get_normalised_path(user_path, &path);
    if (error)
        return error;
    error = mount_disk(disk, path, (int)flags);
    kfree(path);
    return error;
}

static int64_t sys_unmount(uint64_t user_path)
{
    char *path;
    int error = get_normalised_path(user_path, &path);
    if (error)
        return error;
    error = unmount(path);
    kfree(path);
    return error;
}

static int64_t sys_format(uint64_t user_disk, uint64_t user_label, uint64_t flags)
{
    char disk[DISK_NAME_SIZE], label[DISK_LABEL_MAX + 1];
    int error = get_disk_name(user_disk, disk);
    if (error)
        return error;
    int64_t length = copy_string_from_user(label, user_label, sizeof(label));
    if (length < 0)
        return length == -ENAMETOOLONG ? -EINVAL : length;
    return format_disk(disk, label, (int)flags);
}

static int64_t sys_partition_create(uint64_t user_disk, uint64_t start, uint64_t size,
                                    uint64_t flags)
{
    char disk[DISK_NAME_SIZE];
    int error = get_disk_name(user_disk, disk);
    return error ? error : create_partition(disk, start, size, (int)flags);
}

static int64_t sys_partition_delete(uint64_t user_partition)
{
    char partition[DISK_NAME_SIZE];
    int error = get_disk_name(user_partition, partition);
    return error ? error : delete_partition(partition);
}

static int64_t sys_boot_code(uint64_t user_disk, uint64_t user_code, uint64_t size)
{
    char disk[DISK_NAME_SIZE];
    int error = get_disk_name(user_disk, disk);
    if (error)
        return error;
    if (size > MAX_BOOT_CODE_SIZE)
        return -EINVAL;
    void *code = kmalloc(size);
    if (!code)
        return -ENOMEM;
    error = copy_from_user(code, user_code, size) ? write_boot_code(disk, code, size) : -EFAULT;
    kfree(code);
    return error;
}

/* --- Consoles -------------------------------------------------------------- */

/* Returns 0 if the file is a console. */
static int get_console(uint64_t fd, struct console **console)
{
    const struct file *file = get_file(fd);
    if (!file)
        return -EBADF;
    *console = console_from_file(file);
    return *console ? 0 : -ENOTTY;
}

static int64_t sys_console_info(uint64_t fd, uint64_t user_info)
{
    struct console *console;
    int error = get_console(fd, &console);
    if (error)
        return error;
    struct console_info info;
    console_get_info(console, &info);
    return copy_to_user(user_info, &info, sizeof(info)) ? 0 : -EFAULT;
}

static bool is_console_mode(uint64_t mode)
{
    return mode == CONSOLE_LINE_MODE || mode == CONSOLE_RAW_MODE;
}

static int64_t sys_console_mode(uint64_t fd, uint64_t mode)
{
    struct console *console;
    int error = get_console(fd, &console);
    if (error)
        return error;
    if (!is_console_mode(mode))
        return -EINVAL;
    return console_set_mode(console, (enum console_mode)mode);
}

static int64_t sys_console_foreground(uint64_t fd, uint64_t user_group, uint64_t mode)
{
    struct console *console;
    int error = get_console(fd, &console);
    if (error)
        return error;
    int own_group = process_current()->group, group = (int)user_group;
    if (group < 0 || !is_console_mode(mode))
        return -EINVAL;
    if (group == GROUP_INHERIT)
        group = own_group;
    return console_set_foreground(console, own_group, group, (enum console_mode)mode);
}

/* --- Terminals in windows -------------------------------------------------- */

static bool is_terminal_size(uint64_t columns, uint64_t rows)
{
    return columns >= 1 && columns <= TERMINAL_MAX_COLUMNS && rows >= 1 &&
           rows <= TERMINAL_MAX_ROWS;
}

static int64_t sys_terminal_open(uint64_t columns, uint64_t rows, uint64_t user_fds)
{
    if (!is_terminal_size(columns, rows))
        return -EINVAL;
    int fds[2];
    fds[0] = find_free_fd(0);
    fds[1] = fds[0] < 0 ? fds[0] : find_free_fd(fds[0] + 1);
    if (fds[1] < 0)
        return fds[1];

    struct file *window, *console;
    int error = console_create((int)columns, (int)rows, &window, &console);
    if (error)
        return error;
    if (!copy_to_user(user_fds, fds, sizeof(fds))) {
        vfs_close(window);
        vfs_close(console);
        return -EFAULT;
    }
    process_current()->files[fds[0]] = window;
    process_current()->files[fds[1]] = console;
    return 0;
}

static int get_window(uint64_t fd, struct console **console)
{
    const struct file *file = get_file(fd);
    if (!file)
        return -EBADF;
    *console = console_from_window(file);
    return *console ? 0 : -EINVAL;
}

static int64_t sys_terminal_resize(uint64_t fd, uint64_t columns, uint64_t rows)
{
    struct console *console;
    int error = get_window(fd, &console);
    if (error)
        return error;
    if (!is_terminal_size(columns, rows))
        return -EINVAL;
    return console_resize(console, (int)columns, (int)rows);
}

static int64_t sys_terminal_read(uint64_t fd, uint64_t first_row, uint64_t row_count,
                                 uint64_t user_cells, uint64_t user_state)
{
    struct console *console;
    int error = get_window(fd, &console);
    if (error)
        return error;
    if (row_count < 1 || row_count > TERMINAL_MAX_ROWS)
        return -EINVAL;
    console_start_reading(console); /* so what changes in between counts as new */
    struct terminal_state state;
    memset(&state, 0, sizeof(state)); /* the program gets to see all of it */
    for (int row = 0; row < (int)row_count; row++) {
        struct terminal_cell line[TERMINAL_MAX_COLUMNS];
        console_read_screen(console, (int)first_row + row, line, &state);
        size_t size = (size_t)state.columns * sizeof(line[0]);
        if (!copy_to_user(user_cells + (uint64_t)row * size, line, size))
            return -EFAULT;
    }
    return copy_to_user(user_state, &state, sizeof(state)) ? 0 : -EFAULT;
}

/* --- The display ----------------------------------------------------------- */

static int64_t sys_display_open(uint64_t user_info)
{
    int fd = find_free_fd(0);
    if (fd < 0)
        return fd;
    struct file *file;
    int error = display_open(&file);
    if (error)
        return error;
    struct display_info info = { (int)screen_width(), (int)screen_height() };
    if (!copy_to_user(user_info, &info, sizeof(info))) {
        vfs_close(file);
        return -EFAULT;
    }
    process_current()->files[fd] = file;
    return fd;
}

static int check_display(uint64_t fd)
{
    const struct file *file = get_file(fd);
    if (!file)
        return -EBADF;
    return display_is(file) ? 0 : -EINVAL;
}

static int64_t sys_display_draw(uint64_t fd, uint64_t user_colours, uint64_t user_area)
{
    int error = check_display(fd);
    if (error)
        return error;
    struct display_area area;
    if (!copy_from_user(&area, user_area, sizeof(area)))
        return -EFAULT;
    int width = (int)screen_width(), height = (int)screen_height();
    if (area.x < 0 || area.y < 0 || area.width < 0 || area.height < 0 || area.x > width ||
        area.y > height || area.width > width - area.x || area.height > height - area.y)
        return -EINVAL;

    size_t size = (size_t)area.width * sizeof(uint32_t);
    uint32_t *row = kmalloc(size);
    if (!row)
        return -ENOMEM;
    for (int y = area.y; y < area.y + area.height && !error; y++) {
        uint64_t offset = ((uint64_t)y * (uint64_t)width + (uint64_t)area.x) * sizeof(uint32_t);
        if (copy_from_user(row, user_colours + offset, size))
            screen_draw((unsigned)area.x, (unsigned)y, row, (unsigned)area.width);
        else
            error = -EFAULT;
    }
    kfree(row);
    return error;
}

static int64_t sys_display_status(uint64_t user_status)
{
    if (!screen_width())
        return -ENODEV;
    struct display_status status;
    screen_get_status(&status);
    return copy_to_user(user_status, &status, sizeof(status)) ? 0 : -EFAULT;
}

static int64_t sys_display_mode(uint64_t index, uint64_t user_mode)
{
    struct display_mode mode;
    if (!screen_get_mode(index, &mode))
        return 0;
    return copy_to_user(user_mode, &mode, sizeof(mode)) ? 1 : -EFAULT;
}

static int64_t sys_display_resize(uint64_t fd, uint64_t width, uint64_t height)
{
    int error = check_display(fd);
    return error ? error : display_resize((int64_t)width, (int64_t)height);
}

static int64_t sys_display_event(uint64_t fd, uint64_t user_event, uint64_t timeout)
{
    int error = check_display(fd);
    if (error)
        return error;
    struct event event;
    /* Check first, because the event would be lost. */
    if (!user_range_valid(user_event, sizeof(event), true))
        return -EFAULT;
    memset(&event, 0, sizeof(event)); /* the program gets to see all of it */
    int result = display_get_event(&event, tick_after((int64_t)timeout));
    if (result == 1 && !copy_to_user(user_event, &event, sizeof(event)))
        return -EFAULT;
    return result;
}

static int64_t sys_desktop_connect(void)
{
    int fd = find_free_fd(0);
    if (fd < 0)
        return fd;
    int error = display_connect(&process_current()->files[fd]);
    if (error)
        process_current()->files[fd] = NULL;
    return error ? error : fd;
}

static int64_t sys_desktop_accept(uint64_t display)
{
    int error = check_display(display);
    if (error)
        return error;
    struct file *file;
    error = display_accept(&file);
    if (error)
        return error;
    int fd = find_free_fd(0);
    if (fd < 0)
        vfs_close(file); /* or it would have to wait, with nobody knowing for how long */
    else
        process_current()->files[fd] = file;
    return fd;
}

/* --- The network ----------------------------------------------------------- */

#define MAX_PORT 65535

/* Returns 0 if the file is a socket. */
static int get_socket(uint64_t fd, struct socket **socket)
{
    const struct file *file = get_file(fd);
    if (!file)
        return -EBADF;
    *socket = socket_from_file(file);
    return *socket ? 0 : -ENOTSOCK;
}

static int get_socket_and_address(uint64_t fd, uint64_t user_address, struct socket **socket,
                                  struct network_address *address)
{
    int error = get_socket(fd, socket);
    if (error)
        return error;
    if (!copy_from_user(address, user_address, sizeof(*address)))
        return -EFAULT;
    return address->port <= MAX_PORT ? 0 : -EINVAL;
}

static int64_t sys_socket(uint64_t type)
{
    if (type != SOCKET_TCP && type != SOCKET_UDP && type != SOCKET_PING)
        return -EINVAL;
    int fd = find_free_fd(0);
    if (fd < 0)
        return fd;
    struct file *file;
    int error = socket_open((enum socket_type)type, &file);
    if (error)
        return error;
    process_current()->files[fd] = file;
    return fd;
}

static int64_t sys_bind(uint64_t fd, uint64_t user_local)
{
    struct socket *socket;
    struct network_address local;
    int error = get_socket_and_address(fd, user_local, &socket, &local);
    return error ? error : socket_bind(socket, &local);
}

static int64_t sys_connect(uint64_t fd, uint64_t user_remote)
{
    struct socket *socket;
    struct network_address remote;
    int error = get_socket_and_address(fd, user_remote, &socket, &remote);
    return error ? error : socket_connect(socket, &remote);
}

static int64_t sys_listen(uint64_t fd, uint64_t backlog)
{
    struct socket *socket;
    int error = get_socket(fd, &socket);
    return error ? error : socket_listen(socket, (int)backlog);
}

static int64_t sys_accept(uint64_t fd, uint64_t user_remote)
{
    struct socket *socket;
    struct network_address remote;
    int error = get_socket(fd, &socket);
    if (error)
        return error;
    /* Check first, because the connection would be lost. */
    if (user_remote && !user_range_valid(user_remote, sizeof(remote), true))
        return -EFAULT;
    int new_fd = find_free_fd(0);
    if (new_fd < 0)
        return new_fd;
    struct file *file;
    error = socket_accept(socket, &file, &remote);
    if (error)
        return error;
    if (user_remote && !copy_to_user(user_remote, &remote, sizeof(remote))) {
        vfs_close(file);
        return -EFAULT;
    }
    process_current()->files[new_fd] = file;
    return new_fd;
}

static int64_t sys_send(uint64_t fd, uint64_t user_buffer, uint64_t count, uint64_t user_target)
{
    struct socket *socket;
    struct network_address target;
    int error = user_target ? get_socket_and_address(fd, user_target, &socket, &target)
                            : get_socket(fd, &socket);
    if (error)
        return error;
    if (count > MAX_TRANSFER) /* which is more than fits into one message */
        count = MAX_TRANSFER;
    void *buffer = kmalloc(count);
    if (!buffer)
        return -ENOMEM;
    int64_t result = -EFAULT;
    if (copy_from_user(buffer, user_buffer, count))
        result = socket_send(socket, buffer, count, user_target ? &target : NULL);
    kfree(buffer);
    return result;
}

static int64_t sys_receive(uint64_t fd, uint64_t user_buffer, uint64_t count,
                           uint64_t user_source)
{
    struct socket *socket;
    struct network_address source;
    int error = get_socket(fd, &socket);
    if (error)
        return error;
    if (count > MAX_TRANSFER)
        count = MAX_TRANSFER;
    /* Check first, because the data would be lost. */
    if (!user_range_valid(user_buffer, count, true) ||
        (user_source && !user_range_valid(user_source, sizeof(source), true)))
        return -EFAULT;
    void *buffer = kmalloc(count);
    if (!buffer)
        return -ENOMEM;
    int64_t result = socket_receive(socket, buffer, count, &source);
    if (result > 0 && !copy_to_user(user_buffer, buffer, (size_t)result))
        result = -EFAULT;
    if (result >= 0 && user_source && !copy_to_user(user_source, &source, sizeof(source)))
        result = -EFAULT;
    kfree(buffer);
    return result;
}

static int64_t sys_shutdown(uint64_t fd)
{
    struct socket *socket;
    int error = get_socket(fd, &socket);
    return error ? error : socket_shutdown(socket);
}

static int64_t sys_socket_info(uint64_t index, uint64_t user_info)
{
    struct socket_info info;
    memset(&info, 0, sizeof(info)); /* the program gets to see all of it */
    int result = socket_get_info((unsigned)index, &info);
    return result == 1 && !copy_to_user(user_info, &info, sizeof(info)) ? -EFAULT : result;
}

static int64_t sys_network_info(uint64_t index, uint64_t user_info)
{
    struct network_info info;
    net_lock();
    const struct interface *interface = interface_first();
    while (interface && index-- > 0)
        interface = interface->next;
    if (interface)
        interface_get_info(interface, &info);
    net_unlock();
    if (!interface)
        return 0;
    return copy_to_user(user_info, &info, sizeof(info)) ? 1 : -EFAULT;
}

/* Whether an interface can have this address, with a mask whose bits are all at the start. */
static bool are_valid(const struct interface *interface, const struct network_settings *settings)
{
    if (settings->address != interface->settings.address && ip_is_own(settings->address))
        return false;
    uint32_t others = ~settings->mask, own = settings->address & others;
    return settings->address >> 24 != 0 && settings->address >> 24 != ADDRESS_LOOPBACK >> 24 &&
           settings->address >> 29 != 7 && settings->mask != 0 && (others & (others + 1)) == 0 &&
           (others <= 1 || (own != 0 && own != others)) &&
           (settings->gateway == ADDRESS_ANY ||
            (settings->gateway & settings->mask) == (settings->address & settings->mask));
}

static int64_t sys_network_configure(uint64_t user_name, uint64_t user_settings)
{
    char name[INTERFACE_NAME_SIZE];
    struct network_settings settings;
    int64_t length = copy_string_from_user(name, user_name, sizeof(name));
    if (length < 0)
        return length == -ENAMETOOLONG ? -ENODEV : length;
    if (!copy_from_user(&settings, user_settings, sizeof(settings)))
        return -EFAULT;

    int error = 0;
    net_lock();
    struct interface *interface = interface_find(name);
    if (!interface) {
        error = -ENODEV;
    } else if (interface->is_loopback) {
        error = -EPERM;
    } else if (settings.mode == NETWORK_DHCP) {
        dhcp_start(interface);
    } else if (settings.mode == NETWORK_OFF) {
        dhcp_stop(interface);
        interface_configure(interface, &(struct network_settings){ .mode = NETWORK_OFF });
    } else if (settings.mode == NETWORK_MANUAL && are_valid(interface, &settings)) {
        dhcp_stop(interface);
        interface_configure(interface, &settings);
    } else {
        error = -EINVAL;
    }
    net_unlock();
    return error;
}

/* --- Sound ----------------------------------------------------------------- */

static int64_t sys_sound_open(uint64_t rate)
{
    int fd = find_free_fd(0);
    if (fd < 0)
        return fd;
    if (rate > UINT32_MAX)
        return -EINVAL;
    struct file *file;
    int error = sound_open((unsigned)rate, &file);
    if (error)
        return error;
    process_current()->files[fd] = file;
    return fd;
}

static int64_t sys_sound_info(uint64_t user_info)
{
    struct sound_info info;
    int error = sound_get_info(&info);
    return !error && !copy_to_user(user_info, &info, sizeof(info)) ? -EFAULT : error;
}

static int64_t sys_sound_configure(uint64_t user_settings)
{
    struct sound_settings settings;
    return copy_from_user(&settings, user_settings, sizeof(settings)) ? sound_configure(&settings)
                                                                      : -EFAULT;
}

/* --- Graphics cards -------------------------------------------------------- */

static int64_t sys_gpu_open(uint64_t user_info)
{
    int fd = find_free_fd(0);
    if (fd < 0)
        return fd;
    struct gpu_info info;
    struct file *file;
    int error = gpu_open(&info, &file);
    if (error)
        return error;
    if (!copy_to_user(user_info, &info, sizeof(info))) {
        vfs_close(file);
        return -EFAULT;
    }
    process_current()->files[fd] = file;
    return fd;
}

static int get_gpu(uint64_t fd, struct file **result)
{
    *result = get_file(fd);
    if (!*result)
        return -EBADF;
    return gpu_is(*result) ? 0 : -EINVAL;
}

static int64_t sys_gpu_resize(uint64_t fd, uint64_t width, uint64_t height)
{
    struct file *file;
    int error = get_gpu(fd, &file);
    return error ? error : gpu_resize(file, width, height);
}

static int64_t sys_gpu_texture(uint64_t fd, uint64_t number, uint64_t user_texture)
{
    struct file *file;
    int error = get_gpu(fd, &file);
    return error ? error : gpu_set_texture(file, number, user_texture);
}

static int64_t sys_gpu_draw(uint64_t fd, uint64_t user_draws, uint64_t draw_count,
                            uint64_t user_vertices, uint64_t vertex_count)
{
    struct file *file;
    int error = get_gpu(fd, &file);
    return error ? error : gpu_draw(file, user_draws, draw_count, user_vertices, vertex_count);
}

static int64_t sys_gpu_read(uint64_t fd, uint64_t user_colours)
{
    struct file *file;
    int error = get_gpu(fd, &file);
    return error ? error : gpu_read(file, user_colours);
}

static int64_t sys_gpu_update(uint64_t fd, uint64_t number, uint64_t user_update)
{
    struct file *file;
    int error = get_gpu(fd, &file);
    return error ? error : gpu_update_texture(file, number, user_update);
}

/* Only the program that has the display may draw there. */
static int64_t sys_gpu_show(uint64_t fd, uint64_t display, uint64_t user_areas, uint64_t count,
                            uint64_t flags)
{
    struct file *file;
    int error = get_gpu(fd, &file);
    if (!error)
        error = check_display(display);
    return error ? error : gpu_show(file, user_areas, count, flags);
}

/* --- The clock ------------------------------------------------------------- */

static int64_t sys_time(uint64_t user_now)
{
    struct date_time now;
    rtc_read(&now);
    return copy_to_user(user_now, &now, sizeof(now)) ? 0 : -EFAULT;
}

/* --- Random numbers -------------------------------------------------------- */

static int64_t sys_random(uint64_t user_buffer, uint64_t size)
{
    uint8_t bytes[MAX_RANDOM];
    if (size > sizeof(bytes))
        return -EINVAL;
    random_bytes(bytes, size);
    bool copied = copy_to_user(user_buffer, bytes, size);
    memset(bytes, 0, sizeof(bytes));
    return copied ? 0 : -EFAULT;
}

/* --- Messages of the kernel ------------------------------------------------ */

static int64_t sys_messages(uint64_t user_position, uint64_t user_buffer, uint64_t size)
{
    char text[MAX_MESSAGE_TEXT];
    uint64_t position;
    if (!copy_from_user(&position, user_position, sizeof(position)))
        return -EFAULT;
    size_t count = kprintf_read(&position, text, size < sizeof(text) ? size : sizeof(text));
    if (!copy_to_user(user_buffer, text, count) ||
        !copy_to_user(user_position, &position, sizeof(position)))
        return -EFAULT;
    return (int64_t)count;
}

/* --- Power ----------------------------------------------------------------- */

static int64_t sys_power(uint64_t action)
{
    if (action != POWER_OFF && action != POWER_RESTART)
        return -EINVAL;
    struct block_device *disk;
    for (unsigned i = 0; (disk = block_get(i)); i++) {
        block_flush(disk); /* if this fails, trying again would not help either */
        block_put(disk);
    }
    nvme_stop();
    if (action == POWER_RESTART)
        power_restart();
    ata_stop(); /* not for a restart, as the power stays on and hard disks would stop turning */
    power_off();
    ata_resume();
    nvme_resume();
    return -ENOSYS;
}

/* --- Processes ------------------------------------------------------------- */

static int get_arguments(uint64_t user_argv, struct process_arguments *arguments)
{
    arguments->count = 0;
    arguments->size = 0;
    for (;; user_argv += sizeof(uint64_t)) {
        uint64_t user_string;
        if (!copy_from_user(&user_string, user_argv, sizeof(user_string)))
            return -EFAULT;
        if (!user_string)
            return 0;
        if (arguments->count == MAX_ARGUMENTS)
            return -E2BIG;
        int64_t length = copy_string_from_user(arguments->strings + arguments->size,
                                               user_string,
                                               MAX_ARGUMENT_BYTES - arguments->size);
        if (length < 0)
            return length == -ENAMETOOLONG ? -E2BIG : (int)length;
        arguments->size += (size_t)length + 1;
        arguments->count++;
    }
}

static int get_standard_files(uint64_t user_fds, struct file *files[STANDARD_FILES])
{
    int fds[STANDARD_FILES] = { 0, 1, 2 };
    if (user_fds && !copy_from_user(fds, user_fds, sizeof(fds)))
        return -EFAULT;
    for (int i = 0; i < STANDARD_FILES; i++) {
        files[i] = get_file((uint64_t)fds[i]);
        if (!files[i])
            return -EBADF;
    }
    return 0;
}

static int64_t sys_spawn(uint64_t user_path, uint64_t user_argv, uint64_t user_fds,
                         uint64_t group)
{
    struct file *files[STANDARD_FILES];
    int error = get_standard_files(user_fds, files);
    if (error)
        return error;
    char *path;
    error = get_path(user_path, &path);
    if (error)
        return error;

    int result = -ENOMEM;
    struct process_arguments *arguments = kmalloc(sizeof(*arguments));
    if (arguments) {
        result = get_arguments(user_argv, arguments);
        if (!result)
            result = process_spawn(path, arguments, files, (int)group);
    }
    kfree(arguments);
    kfree(path);
    return result;
}

static int64_t sys_wait(uint64_t id, uint64_t user_status, uint64_t flags)
{
    if (flags & ~(uint64_t)WAIT_NO_BLOCK)
        return -EINVAL;
    int status;
    /* Check first, because the status can only be had once. */
    if (user_status && !user_range_valid(user_status, sizeof(status), true))
        return -EFAULT;
    int result = process_wait((int)id, &status, !(flags & WAIT_NO_BLOCK));
    if (result > 0 && user_status && !copy_to_user(user_status, &status, sizeof(status)))
        return -EFAULT;
    return result;
}

static int64_t sys_process_info(uint64_t after, uint64_t user_info)
{
    struct process_info info;
    memset(&info, 0, sizeof(info)); /* the program gets to see all of it */
    int result = process_get_info((int)after, &info);
    return result == 1 && !copy_to_user(user_info, &info, sizeof(info)) ? -EFAULT : result;
}

static int64_t sys_system_info(uint64_t user_info)
{
    struct system_info info = {
        .uptime = timer_ticks() * 1000 / TIMER_HZ,
        .idle_time = thread_idle_ticks() * 1000 / TIMER_HZ,
        .processors = smp_cpu_count(),
        .total_memory = pmm_total_frames() * PAGE_SIZE,
        .free_memory = pmm_free_frames() * PAGE_SIZE,
        .has_gpu = gpu_is_there(),
        .gpu_busy_time = gpu_busy_ticks() * 1000 / TIMER_HZ,
    };
    _Static_assert(MAX_CPUS <= PROCESSORS_MAX, "every CPU needs a place");
    for (unsigned i = 0; i < smp_cpu_count(); i++)
        info.processor_idle_time[i] = thread_cpu_idle_ticks(i) * 1000 / TIMER_HZ;
    return copy_to_user(user_info, &info, sizeof(info)) ? 0 : -EFAULT;
}

static int64_t dispatch(uint64_t number, const uint64_t *arguments)
{
    switch (number) {
    case SYS_EXIT:
        process_exit((int)(arguments[0] & 0xFF));
    case SYS_YIELD:
        thread_yield();
        return 0;
    case SYS_SLEEP:
        /* The limit, about 35 years, keeps the arithmetic from overflowing. */
        thread_sleep(arguments[0] < MAX_SLEEP ? arguments[0] : MAX_SLEEP);
        return 0;
    case SYS_UPTIME:
        return (int64_t)(timer_ticks() * 1000 / TIMER_HZ);
    case SYS_GETPID:
        return process_current()->id;
    case SYS_SPAWN:
        return sys_spawn(arguments[0], arguments[1], arguments[2], arguments[3]);
    case SYS_WAIT:
        return sys_wait(arguments[0], arguments[1], arguments[2]);
    case SYS_OPEN:
        return sys_open(arguments[0], arguments[1]);
    case SYS_CLOSE:
        return sys_close(arguments[0]);
    case SYS_READ:
        return sys_read(arguments[0], arguments[1], arguments[2]);
    case SYS_WRITE:
        return sys_write(arguments[0], arguments[1], arguments[2]);
    case SYS_READ_DIRECTORY:
        return sys_read_directory(arguments[0], arguments[1]);
    case SYS_MKDIR:
        return sys_mkdir(arguments[0]);
    case SYS_REMOVE:
        return sys_remove(arguments[0], arguments[1]);
    case SYS_CHDIR:
        return sys_chdir(arguments[0]);
    case SYS_GETCWD:
        return sys_getcwd(arguments[0], arguments[1]);
    case SYS_RENAME:
        return sys_rename(arguments[0], arguments[1]);
    case SYS_STAT:
        return sys_stat(arguments[0], arguments[1]);
    case SYS_KILL:
        return process_kill_group((int)arguments[0]);
    case SYS_CONSOLE_INFO:
        return sys_console_info(arguments[0], arguments[1]);
    case SYS_CONSOLE_MODE:
        return sys_console_mode(arguments[0], arguments[1]);
    case SYS_CONSOLE_FOREGROUND:
        return sys_console_foreground(arguments[0], arguments[1], arguments[2]);
    case SYS_PIPE:
        return sys_pipe(arguments[0]);
    case SYS_DISK_INFO:
        return sys_disk_info(arguments[0], arguments[1]);
    case SYS_MOUNT:
        return sys_mount(arguments[0], arguments[1], arguments[2]);
    case SYS_UNMOUNT:
        return sys_unmount(arguments[0]);
    case SYS_FORMAT:
        return sys_format(arguments[0], arguments[1], arguments[2]);
    case SYS_GROW:
        return process_grow(arguments[0]);
    case SYS_SHRINK:
        return process_shrink(arguments[0], arguments[1]);
    case SYS_POWER:
        return sys_power(arguments[0]);
    case SYS_DISPLAY_OPEN:
        return sys_display_open(arguments[0]);
    case SYS_DISPLAY_DRAW:
        return sys_display_draw(arguments[0], arguments[1], arguments[2]);
    case SYS_DISPLAY_EVENT:
        return sys_display_event(arguments[0], arguments[1], arguments[2]);
    case SYS_TERMINAL_OPEN:
        return sys_terminal_open(arguments[0], arguments[1], arguments[2]);
    case SYS_TERMINAL_RESIZE:
        return sys_terminal_resize(arguments[0], arguments[1], arguments[2]);
    case SYS_TERMINAL_READ:
        return sys_terminal_read(arguments[0], arguments[1], arguments[2], arguments[3],
                                 arguments[4]);
    case SYS_TIME:
        return sys_time(arguments[0]);
    case SYS_PARTITION_CREATE:
        return sys_partition_create(arguments[0], arguments[1], arguments[2], arguments[3]);
    case SYS_PARTITION_DELETE:
        return sys_partition_delete(arguments[0]);
    case SYS_PROCESS_INFO:
        return sys_process_info(arguments[0], arguments[1]);
    case SYS_PROCESS_KILL:
        return process_kill((int)arguments[0]);
    case SYS_SYSTEM_INFO:
        return sys_system_info(arguments[0]);
    case SYS_WAIT_FILES:
        return sys_wait_files(arguments[0], arguments[1], arguments[2], arguments[3]);
    case SYS_DESKTOP_CONNECT:
        return sys_desktop_connect();
    case SYS_DESKTOP_ACCEPT:
        return sys_desktop_accept(arguments[0]);
    case SYS_SOCKET:
        return sys_socket(arguments[0]);
    case SYS_BIND:
        return sys_bind(arguments[0], arguments[1]);
    case SYS_CONNECT:
        return sys_connect(arguments[0], arguments[1]);
    case SYS_LISTEN:
        return sys_listen(arguments[0], arguments[1]);
    case SYS_ACCEPT:
        return sys_accept(arguments[0], arguments[1]);
    case SYS_SEND:
        return sys_send(arguments[0], arguments[1], arguments[2], arguments[3]);
    case SYS_RECEIVE:
        return sys_receive(arguments[0], arguments[1], arguments[2], arguments[3]);
    case SYS_SHUTDOWN:
        return sys_shutdown(arguments[0]);
    case SYS_SOCKET_INFO:
        return sys_socket_info(arguments[0], arguments[1]);
    case SYS_NETWORK_INFO:
        return sys_network_info(arguments[0], arguments[1]);
    case SYS_NETWORK_CONFIGURE:
        return sys_network_configure(arguments[0], arguments[1]);
    case SYS_RANDOM:
        return sys_random(arguments[0], arguments[1]);
    case SYS_BOOT_CODE:
        return sys_boot_code(arguments[0], arguments[1], arguments[2]);
    case SYS_MESSAGES:
        return sys_messages(arguments[0], arguments[1], arguments[2]);
    case SYS_SOUND_OPEN:
        return sys_sound_open(arguments[0]);
    case SYS_SOUND_INFO:
        return sys_sound_info(arguments[0]);
    case SYS_SOUND_CONFIGURE:
        return sys_sound_configure(arguments[0]);
    case SYS_GPU_OPEN:
        return sys_gpu_open(arguments[0]);
    case SYS_GPU_RESIZE:
        return sys_gpu_resize(arguments[0], arguments[1], arguments[2]);
    case SYS_GPU_TEXTURE:
        return sys_gpu_texture(arguments[0], arguments[1], arguments[2]);
    case SYS_GPU_DRAW:
        return sys_gpu_draw(arguments[0], arguments[1], arguments[2], arguments[3],
                            arguments[4]);
    case SYS_GPU_READ:
        return sys_gpu_read(arguments[0], arguments[1]);
    case SYS_DISPLAY_STATUS:
        return sys_display_status(arguments[0]);
    case SYS_DISPLAY_MODE:
        return sys_display_mode(arguments[0], arguments[1]);
    case SYS_DISPLAY_RESIZE:
        return sys_display_resize(arguments[0], arguments[1], arguments[2]);
    case SYS_GPU_UPDATE:
        return sys_gpu_update(arguments[0], arguments[1], arguments[2]);
    case SYS_GPU_SHOW:
        return sys_gpu_show(arguments[0], arguments[1], arguments[2], arguments[3], arguments[4]);
    default:
        return -ENOSYS;
    }
}

/* Called by syscall_entry in usermode.asm, with interrupts enabled. */
int64_t syscall_dispatch(const struct syscall_frame *frame);

int64_t syscall_dispatch(const struct syscall_frame *frame)
{
    int64_t result = dispatch(frame->number, frame->arguments);
    process_check_killed();
    return result;
}
