#include <network.h>

/*
 * ping [-c count] [-s size] host
 *
 * Send a message to a computer every second, which it has to send back, and show how long that
 * takes. Goes on until Ctrl-C unless there is a count. Exits with 0 if there was any answer.
 */

#define INTERVAL     1000  /* milliseconds */
#define LAST_TIMEOUT 2000  /* for the last answer */
#define DEFAULT_SIZE 56
#define MAX_NUMBER   65535 /* that fits into a message */

static uint8_t sent[MAX_MESSAGE], received[MAX_MESSAGE];

static uint32_t answers;

static void send_message(int fd, struct network_address *target, uint32_t size)
{
    uint64_t now = uptime();
    if (size >= sizeof(now))
        memcpy(sent, &now, sizeof(now));
    int64_t result = send_to(fd, sent, size, target);
    if (result < 0)
        complain("ping", "sending", (int)result);
}

/* Show an answer. Returns whether it was one to the latest message. */
static bool receive_answer(int fd, uint32_t number, uint64_t sent_at)
{
    struct network_address source;
    int64_t size = receive_from(fd, received, sizeof(received), &source);
    if (size < 0) {
        complain("ping", "no answer", (int)size);
        return false;
    }
    /* The message says when it was sent, if there is room for that. */
    if ((size_t)size >= sizeof(sent_at))
        memcpy(&sent_at, received, sizeof(sent_at));
    char address[ADDRESS_TEXT_SIZE];
    printf("%ld bytes from %s: number %u, %lu ms\n", size,
           format_address(address, source.address), source.port, uptime() - sent_at);
    answers++;
    return source.port == number;
}

int main(int argc, char **argv)
{
    uint32_t count = 0, size = DEFAULT_SIZE;
    bool valid = true;
    int i = 1;
    for (; i + 1 < argc && argv[i][0] == '-' && valid; i += 2) {
        if (strcmp(argv[i], "-c") == 0)
            valid = parse_number(argv[i + 1], MAX_NUMBER, &count) && count > 0;
        else
            valid = strcmp(argv[i], "-s") == 0 && parse_number(argv[i + 1], MAX_MESSAGE, &size);
    }
    if (!valid || i != argc - 1 || argv[i][0] == '-') {
        fdprintf(STDERR, "usage: ping [-c count] [-s size] host\n");
        return 2;
    }

    struct network_address target;
    int error = find_address(argv[i], &target.address);
    if (error) {
        complain("ping", argv[i], error == -ENOENT ? -EHOSTUNREACH : error);
        return 1;
    }
    int fd = open_socket(SOCKET_PING);
    if (fd < 0) {
        complain("ping", "socket", fd);
        return 1;
    }
    char address[ADDRESS_TEXT_SIZE];
    printf("Asking %s (%s) with %u bytes\n", argv[i], format_address(address, target.address),
           size);
    for (size_t j = 0; j < sizeof(sent); j++)
        sent[j] = (uint8_t)j;

    for (uint32_t number = 1; count == 0 || number <= count; number++) {
        bool is_last = number == count;
        uint64_t now = uptime(), start = now, ready;
        uint64_t next = start + (is_last ? LAST_TIMEOUT : INTERVAL);
        target.port = number & MAX_NUMBER;
        send_message(fd, &target, size);
        while ((now = uptime()) < next && wait_files(&fd, 1, &ready, (int64_t)(next - now)) > 0) {
            if (receive_answer(fd, target.port, start) && is_last)
                break;
        }
    }
    printf("%u of %u answered\n", answers, count);
    return answers > 0 ? 0 : 1;
}
