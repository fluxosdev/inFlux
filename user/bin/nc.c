#include <network.h>

/*
 * nc [-u] host port
 * nc -l [-u] port
 *
 * Connect to a computer, or wait until one connects. Then send the input, and print what arrives.
 * With -u, use single messages (UDP) instead of a connection (TCP).
 */

static bool messages;

static uint8_t buffer[MAX_TRANSFER];

_Noreturn static void fail(const char *subject, int error)
{
    complain("nc", subject, error);
    exit(1);
}

/* Wait for somebody. Returns a socket that is connected with them. */
static int wait_for_other(uint32_t port)
{
    int fd = open_socket(messages ? SOCKET_UDP : SOCKET_TCP);
    int error = fd < 0 ? fd : bind_socket(fd, &(struct network_address){ ADDRESS_ANY, port });
    if (!error && !messages)
        error = listen_socket(fd, 1);
    if (error)
        fail("listening", error);
    if (!messages) {
        int connection = accept_socket(fd, NULL);
        if (connection < 0)
            fail("listening", connection);
        close(fd); /* so that others are refused */
        return connection;
    }
    /* The first message tells who it is. */
    struct network_address source;
    int64_t size = receive_from(fd, buffer, sizeof(buffer), &source);
    if (size < 0)
        fail("listening", (int)size);
    write_output(buffer, (size_t)size);
    error = connect_socket(fd, &source);
    if (error)
        fail("connecting", error);
    return fd;
}

static int connect_to(const char *host, uint32_t port)
{
    struct network_address remote = { .port = port };
    int error = find_address(host, &remote.address);
    if (error)
        fail(host, error == -ENOENT ? -EHOSTUNREACH : error);
    int fd = open_socket(messages ? SOCKET_UDP : SOCKET_TCP);
    if (fd < 0)
        fail("socket", fd);
    error = connect_socket(fd, &remote);
    if (error)
        fail(host, error);
    return fd;
}

static void send_all(int fd, size_t size)
{
    int error = write_all(fd, buffer, size);
    if (error)
        fail("sending", error);
}

/* Pass on data in both directions until both are done. But if the other side is, a user should not
 * have to end the input as well. */
static void exchange(int fd)
{
    struct console_info console;
    bool has_user = console_info(STDIN, &console) == 0;
    bool input_open = true, other_open = true;
    while (other_open || (input_open && !has_user)) {
        int files[2], count = 0;
        if (other_open)
            files[count++] = fd;
        if (input_open)
            files[count++] = STDIN;
        uint64_t ready;
        int result = wait_files(files, count, &ready, -1);
        if (result < 0)
            fail("waiting", result);
        bool from_other = other_open && ready & 1;
        bool from_input = input_open && ready & 1ul << (count - 1);
        if (from_other) {
            int64_t size = read(fd, buffer, sizeof(buffer));
            if (size < 0)
                fail("receiving", (int)size);
            if (size == 0 && !messages)
                other_open = false;
            int error = write_output(buffer, (size_t)size);
            if (error)
                fail("output", error);
        }
        if (from_input) {
            int64_t size = read(STDIN, buffer, messages ? 1024 : sizeof(buffer));
            if (size < 0)
                fail("input", (int)size);
            if (size > 0) {
                send_all(fd, (size_t)size);
                continue;
            }
            input_open = false;
            if (messages)
                return; /* there is no way to know whether anything more will arrive */
            result = shutdown_socket(fd);
            if (result < 0)
                fail("sending", result);
        }
    }
}

int main(int argc, char **argv)
{
    bool listens = false, valid = true;
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (strcmp(argv[i], "-l") == 0)
            listens = true;
        else if (strcmp(argv[i], "-u") == 0)
            messages = true;
        else
            valid = false;
    }
    uint32_t port;
    if (!valid || argc - i != (listens ? 1 : 2) || !parse_number(argv[argc - 1], 65535, &port) ||
        port == 0) {
        fdprintf(STDERR, "usage: nc [-u] host port\n"
                         "       nc -l [-u] port\n");
        return 2;
    }
    int fd = listens ? wait_for_other(port) : connect_to(argv[i], port);
    exchange(fd);
    close(fd);
    return 0;
}
