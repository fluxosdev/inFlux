#include "net/nettest.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "abi/errno.h"
#include "abi/network.h"
#include "arch/x86_64/timer.h"
#include "fs/vfs.h"
#include "kernel/panic.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "net/interface.h"
#include "net/ip.h"
#include "net/packet.h"
#include "net/socket.h"
#include "net/tcp.h"
#include "proc/thread.h"

#define CHECK(condition) \
    do { \
        if (!(condition)) \
            panic("nettest: failed at %s:%d: %s", __FILE__, __LINE__, #condition); \
    } while (0)

#define ROUNDS 3
#define PORT   1000 /* the first one that is used here */

static struct network_address here(uint32_t port)
{
    return (struct network_address){ ADDRESS_LOOPBACK, port };
}

static struct file *open(enum socket_type type)
{
    struct file *file;
    CHECK(socket_open(type, &file) == 0);
    return file;
}

/* Open a socket with a port of its own. */
static struct file *open_at(enum socket_type type, uint32_t port)
{
    struct file *file = open(type);
    struct network_address local = here(port);
    CHECK(socket_bind(socket_from_file(file), &local) == 0);
    return file;
}

static int connect(struct file *file, uint32_t port)
{
    struct network_address remote = here(port);
    return socket_connect(socket_from_file(file), &remote);
}

static bool is_ready(struct file *file, uint64_t milliseconds)
{
    uint64_t ready;
    return vfs_wait(&file, 1, timer_ticks_after(milliseconds), &ready) == 1;
}

static uint8_t pattern(size_t i)
{
    return (uint8_t)(i * 7 + i / 251 + i / 65521);
}

static void fill(uint8_t *buffer, size_t size, size_t offset)
{
    for (size_t i = 0; i < size; i++)
        buffer[i] = pattern(offset + i);
}

static bool matches(const uint8_t *buffer, size_t size, size_t offset)
{
    for (size_t i = 0; i < size; i++) {
        if (buffer[i] != pattern(offset + i))
            return false;
    }
    return true;
}

/* --- Things that go wrong -------------------------------------------------- */

static uint64_t next_random(void)
{
    static uint64_t random = 0x9E3779B97F4A7C15;
    random ^= random << 13;
    random ^= random >> 7;
    random ^= random << 17;
    return random;
}

/* About every tenth packet has an accident. */
static enum packet_fate spoil(struct packet *packet)
{
    uint64_t random = next_random();
    switch (random % 40) {
    case 0:
        return PACKET_IS_LOST;
    case 1:
        packet->data[(random >> 8) % packet->size] ^= (uint8_t)(1 << (random >> 40) % 8);
        return PACKET_ARRIVES;
    case 2:
        return PACKET_ARRIVES_TWICE;
    case 3:
        return PACKET_OVERTAKES;
    default:
        return PACKET_ARRIVES;
    }
}

static enum packet_fate lose(struct packet *packet)
{
    (void)packet;
    return PACKET_IS_LOST;
}

static void set_filter(enum packet_fate (*filter)(struct packet *packet))
{
    net_lock();
    loopback_filter = filter;
    net_unlock();
}

/* --- Messages -------------------------------------------------------------- */

static void test_checksum(void)
{
    /* The example of RFC 1071. */
    const uint8_t data[] = { 0x00, 0x01, 0xF2, 0x03, 0xF4, 0xF5, 0xF6, 0xF7 };
    CHECK(checksum_finish(checksum_add(0, data, sizeof(data))) == (uint16_t)~0xDDF2);
    CHECK(checksum_finish(checksum_add(checksum_add(0, data, 2), data + 2, 5)) ==
          checksum_finish(checksum_add(0, data, 7)));
}

static void test_ping(uint8_t *buffer, uint8_t *received)
{
    struct file *file = open(SOCKET_PING);
    struct socket *socket = socket_from_file(file);
    const size_t sizes[] = { 0, 1, 56, 1473, 16356, 16357, 40001, MAX_MESSAGE };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        struct network_address target = here((uint32_t)i + 1), source;
        fill(buffer, sizes[i], i);
        CHECK(socket_send(socket, buffer, sizes[i], &target) == (int64_t)sizes[i]);
        CHECK(is_ready(file, 1000));
        CHECK(socket_receive(socket, received, MAX_MESSAGE, &source) == (int64_t)sizes[i]);
        CHECK(source.address == ADDRESS_LOOPBACK && source.port == i + 1);
        CHECK(memcmp(buffer, received, sizes[i]) == 0);
    }
    CHECK(vfs_write(file, buffer, 1) == -EDESTADDRREQ);
    struct network_address nowhere = { 0xE0000001, 1 };
    CHECK(socket_send(socket, buffer, 1, &nowhere) == -ENETUNREACH);
    vfs_close(file);
}

static void test_messages(uint8_t *buffer, uint8_t *received)
{
    struct file *a = open_at(SOCKET_UDP, PORT), *b = open(SOCKET_UDP);
    struct network_address target = here(PORT), source;
    fill(buffer, MAX_MESSAGE, 0);

    /* The answer goes to where the message came from. What does not fit is lost. */
    CHECK(socket_send(socket_from_file(b), "hello", 5, &target) == 5);
    CHECK(socket_receive(socket_from_file(a), received, 4, &source) == 4);
    CHECK(memcmp(received, "hell", 4) == 0 && source.address == ADDRESS_LOOPBACK);
    CHECK(socket_send(socket_from_file(a), buffer, MAX_MESSAGE, &source) == MAX_MESSAGE);
    CHECK(vfs_read(b, received, MAX_MESSAGE) == MAX_MESSAGE);
    CHECK(memcmp(buffer, received, MAX_MESSAGE) == 0);
    CHECK(socket_send(socket_from_file(a), "", 0, &source) == 0); /* this is a message too */
    CHECK(is_ready(b, 1000) && vfs_read(b, received, 1) == 0);
    CHECK(!is_ready(b, 20));
    CHECK(socket_send(socket_from_file(a), buffer, MAX_MESSAGE + 1, &source) == -EMSGSIZE);

    /* Who is connected only hears the one other. */
    CHECK(connect(b, PORT + 1) == 0);
    CHECK(socket_send(socket_from_file(a), "x", 1, &source) == 1);
    CHECK(!is_ready(b, 20));
    /* Nobody has this port, which comes back as an error, once. */
    CHECK(vfs_write(b, "x", 1) == 1);
    CHECK(is_ready(b, 1000) && vfs_read(b, received, 1) == -ECONNREFUSED);
    CHECK(!is_ready(b, 20));

    struct file *c = open(SOCKET_UDP);
    CHECK(socket_bind(socket_from_file(c), &target) == -EADDRINUSE);
    CHECK(socket_bind(socket_from_file(c), &(struct network_address){ 0x01020304, 5 }) ==
          -EADDRNOTAVAIL);
    CHECK(socket_listen(socket_from_file(c), 1) == -EOPNOTSUPP);
    vfs_close(a);
    CHECK(socket_bind(socket_from_file(c), &target) == 0);
    vfs_close(b);
    vfs_close(c);
}

/* --- Connections ----------------------------------------------------------- */

/* Connect two sockets with each other. */
static void open_connection(uint32_t port, struct file **client, struct file **server)
{
    struct file *listener = open_at(SOCKET_TCP, port);
    struct network_address remote;
    CHECK(socket_listen(socket_from_file(listener), 1) == 0);
    CHECK(!is_ready(listener, 0));
    *client = open(SOCKET_TCP);
    CHECK(connect(*client, port) == 0);
    /* The client is content as soon as it has an answer. If its confirmation of that gets lost, the
     * server notices only when it tries again. */
    CHECK(is_ready(listener, loopback_filter ? 20000 : 500));
    CHECK(socket_accept(socket_from_file(listener), server, &remote) == 0);
    CHECK(remote.address == ADDRESS_LOOPBACK);
    CHECK(remote.port == socket_from_file(*client)->local.port);
    vfs_close(listener);
}

static bool reads(struct file *file, const char *text)
{
    char buffer[64];
    int64_t count = vfs_read(file, buffer, sizeof(buffer));
    return count == (int64_t)strlen(text) && memcmp(buffer, text, (size_t)count) == 0;
}

static void test_connection(void)
{
    struct file *client, *server;
    open_connection(PORT, &client, &server);
    CHECK(vfs_write(client, "question", 8) == 8 && reads(server, "question"));
    CHECK(vfs_write(server, "answer", 6) == 6 && reads(client, "answer"));
    CHECK(connect(client, PORT) == -EISCONN);

    /* One side is done, but the other can go on. */
    CHECK(socket_shutdown(socket_from_file(client)) == 0);
    CHECK(vfs_write(client, "x", 1) == -EPIPE);
    CHECK(reads(server, "") && reads(server, ""));
    CHECK(vfs_write(server, "more", 4) == 4 && reads(client, "more"));
    vfs_close(server);
    CHECK(reads(client, ""));
    vfs_close(client);

    /* Who closes without having read everything aborts the connection. */
    open_connection(PORT, &client, &server);
    CHECK(vfs_write(client, "unread", 6) == 6 && is_ready(server, 1000));
    vfs_close(server);
    char byte;
    CHECK(vfs_read(client, &byte, 1) == -ECONNRESET);
    CHECK(vfs_write(client, "x", 1) == -ECONNRESET);
    vfs_close(client);

    /* The same if something arrives after that. */
    open_connection(PORT, &client, &server);
    vfs_close(server);
    CHECK(reads(client, "") && vfs_write(client, "x", 1) == 1);
    while (vfs_write(client, "x", 1) == 1)
        thread_sleep(1);
    CHECK(vfs_write(client, "x", 1) == -ECONNRESET);
    vfs_close(client);
}

static void test_refusal(void)
{
    struct file *file = open(SOCKET_TCP);
    char byte;
    CHECK(vfs_read(file, &byte, 1) == -ENOTCONN && vfs_write(file, "x", 1) == -ENOTCONN);
    CHECK(connect(file, PORT) == -ECONNREFUSED);
    vfs_close(file);

    /* More want to connect than can wait. The one that got no answer tries again later. */
    struct file *listener = open_at(SOCKET_TCP, PORT);
    CHECK(socket_listen(socket_from_file(listener), 2) == 0);
    struct file *second = open(SOCKET_TCP);
    CHECK(socket_bind(socket_from_file(second), &(struct network_address){ 0, PORT }) ==
          -EADDRINUSE);
    file = open(SOCKET_TCP);
    CHECK(connect(file, PORT) == 0 && connect(second, PORT) == 0);
    CHECK(vfs_write(second, "early", 5) == 5);
    vfs_close(listener); /* which aborts them */
    CHECK(vfs_read(file, &byte, 1) == -ECONNRESET && vfs_read(second, &byte, 1) == -ECONNRESET);
    vfs_close(file);
    vfs_close(second);
}

struct connecting {
    struct file *file;
    uint32_t port;
    int result;
    bool done;
};

static void connect_in_thread(void *argument)
{
    struct connecting *connecting = argument;
    connecting->result = connect(connecting->file, connecting->port);
    __atomic_store_n(&connecting->done, true, __ATOMIC_RELEASE);
}

/* Two sockets connect to each other at the same time, and nobody listens. */
static void test_simultaneous(void)
{
    struct connecting sides[2];
    set_filter(lose); /* until both have started */
    for (uint32_t i = 0; i < 2; i++) {
        sides[i] = (struct connecting){ .file = open_at(SOCKET_TCP, PORT + i),
                                        .port = PORT + 1 - i };
        CHECK(thread_create("connect", connect_in_thread, &sides[i]));
    }
    thread_sleep(100);
    set_filter(NULL);
    for (int i = 0; i < 2; i++) {
        while (!__atomic_load_n(&sides[i].done, __ATOMIC_ACQUIRE))
            thread_sleep(1);
        CHECK(sides[i].result == 0);
    }
    CHECK(vfs_write(sides[0].file, "a", 1) == 1 && vfs_write(sides[1].file, "b", 1) == 1);
    CHECK(reads(sides[0].file, "b") && reads(sides[1].file, "a"));
    vfs_close(sides[0].file);
    vfs_close(sides[1].file);
}

/* --- Lots of data ---------------------------------------------------------- */

struct writing {
    struct file *file;
    size_t size;
    uint8_t *buffer;
    bool done;
};

#define CHUNK 50000

static void write_in_thread(void *argument)
{
    struct writing *writing = argument;
    for (size_t offset = 0; offset < writing->size;) {
        size_t size = 1 + next_random() % CHUNK;
        if (size > writing->size - offset)
            size = writing->size - offset;
        fill(writing->buffer, size, offset);
        CHECK(vfs_write(writing->file, writing->buffer, size) == (int64_t)size);
        offset += size;
    }
    CHECK(socket_shutdown(socket_from_file(writing->file)) == 0);
    __atomic_store_n(&writing->done, true, __ATOMIC_RELEASE);
}

/* Send data in one direction, and read it only after a while. */
static void transfer(struct file *from, struct file *to, size_t size, uint64_t delay,
                     uint8_t *buffer, uint8_t *received)
{
    struct writing writing = { .file = from, .size = size, .buffer = buffer };
    CHECK(thread_create("write", write_in_thread, &writing));
    thread_sleep(delay);
    CHECK(delay == 0 || !__atomic_load_n(&writing.done, __ATOMIC_ACQUIRE)); /* it has to wait */
    size_t offset = 0;
    for (int64_t count; (count = vfs_read(to, received, 1 + next_random() % CHUNK)) != 0;) {
        CHECK(count > 0 && matches(received, (size_t)count, offset));
        offset += (size_t)count;
    }
    CHECK(offset == size);
    while (!__atomic_load_n(&writing.done, __ATOMIC_ACQUIRE))
        thread_sleep(1);
}

static void test_transfer(uint8_t *buffer, uint8_t *received)
{
    struct file *client, *server;
    open_connection(PORT, &client, &server);
    transfer(client, server, 8 << 20, 0, buffer, received);
    /* The first one has nothing more to say, but still listens. There is no room at first. */
    transfer(server, client, 1 << 20, 1500, buffer, received);
    vfs_close(client);
    vfs_close(server);

    set_filter(spoil);
    open_connection(PORT, &client, &server);
    transfer(client, server, 2 << 20, 0, buffer, received);
    transfer(server, client, 2 << 20, 0, buffer, received);
    set_filter(NULL);
    vfs_close(client);
    vfs_close(server);
}

/* --- All together ---------------------------------------------------------- */

/* Wait until all connections are over, except for those that just wait for late packets. */
static void finish_connections(void)
{
    for (bool busy = true; busy;) {
        thread_sleep(10);
        net_lock();
        busy = false;
        tcp_forget_finished();
        for (const struct tcp_connection *c = tcp_first(); c; c = c->next)
            busy = true;
        net_unlock();
    }
}

void nettest_run(const char *cmdline)
{
    if (strcmp(cmdline, "test=net") != 0)
        return;

    uint8_t *buffer = kmalloc(MAX_MESSAGE + 1), *received = kmalloc(MAX_MESSAGE);
    CHECK(buffer && received);
    unsigned threads = thread_count();
    size_t bytes = 0;
    for (int round = 0; round < ROUNDS; round++) {
        test_checksum();
        test_ping(buffer, received);
        test_messages(buffer, received);
        kprintf("nettest: messages ok\n");
        test_connection();
        test_refusal();
        test_simultaneous();
        kprintf("nettest: connections ok\n");
        uint64_t start = timer_ticks();
        test_transfer(buffer, received);
        kprintf("nettest: transfers ok, %lu ms\n", (timer_ticks() - start) * 1000 / TIMER_HZ);
        finish_connections();
        while (thread_count() > threads)
            thread_sleep(1);
        if (round == 0)
            bytes = heap_check();
    }
    if (heap_check() != bytes)
        panic("nettest: %ld bytes of heap leaked", (long)(heap_check() - bytes));
    kfree(buffer);
    kfree(received);
    kprintf("nettest: all passed\n");
}
