#include <network.h>

/* start.asm */
int64_t system_call(uint64_t number, uint64_t a, uint64_t b, uint64_t c, uint64_t d);

int open_socket(enum socket_type type)
{
    return (int)system_call(SYS_SOCKET, (uint64_t)type, 0, 0, 0);
}

int bind_socket(int fd, const struct network_address *local)
{
    return (int)system_call(SYS_BIND, (uint64_t)fd, (uint64_t)local, 0, 0);
}

int connect_socket(int fd, const struct network_address *remote)
{
    return (int)system_call(SYS_CONNECT, (uint64_t)fd, (uint64_t)remote, 0, 0);
}

int listen_socket(int fd, int backlog)
{
    return (int)system_call(SYS_LISTEN, (uint64_t)fd, (uint64_t)backlog, 0, 0);
}

int accept_socket(int fd, struct network_address *remote)
{
    return (int)system_call(SYS_ACCEPT, (uint64_t)fd, (uint64_t)remote, 0, 0);
}

int64_t send_to(int fd, const void *buffer, size_t count, const struct network_address *target)
{
    return system_call(SYS_SEND, (uint64_t)fd, (uint64_t)buffer, count, (uint64_t)target);
}

int64_t receive_from(int fd, void *buffer, size_t count, struct network_address *source)
{
    return system_call(SYS_RECEIVE, (uint64_t)fd, (uint64_t)buffer, count, (uint64_t)source);
}

int shutdown_socket(int fd)
{
    return (int)system_call(SYS_SHUTDOWN, (uint64_t)fd, 0, 0, 0);
}

int socket_info(unsigned index, struct socket_info *info)
{
    return (int)system_call(SYS_SOCKET_INFO, index, (uint64_t)info, 0, 0);
}

int network_info(unsigned index, struct network_info *info)
{
    return (int)system_call(SYS_NETWORK_INFO, index, (uint64_t)info, 0, 0);
}

int configure_network(const char *name, const struct network_settings *settings)
{
    return (int)system_call(SYS_NETWORK_CONFIGURE, (uint64_t)name, (uint64_t)settings, 0, 0);
}

/* --- Text ------------------------------------------------------------------ */

/* Read a number and move on to what comes after it. */
static bool take_number(const char **text, uint32_t max, uint32_t *number)
{
    const char *c = *text;
    uint64_t value = 0;
    for (; *c >= '0' && *c <= '9' && value <= max; c++)
        value = value * 10 + (uint64_t)(*c - '0');
    if (c == *text || value > max)
        return false;
    *text = c;
    *number = (uint32_t)value;
    return true;
}

bool parse_number(const char *text, uint32_t max, uint32_t *number)
{
    return take_number(&text, max, number) && !*text;
}

bool parse_address(const char *text, uint32_t *address)
{
    uint32_t result = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t part;
        if ((i > 0 && *text++ != '.') || !take_number(&text, 255, &part))
            return false;
        result = result << 8 | part;
    }
    if (*text)
        return false;
    *address = result;
    return true;
}

char *format_address(char *text, uint32_t address)
{
    snprintf(text, ADDRESS_TEXT_SIZE, "%u.%u.%u.%u", address >> 24, address >> 16 & 0xFF,
             address >> 8 & 0xFF, address & 0xFF);
    return text;
}

/* --- Names (DNS, RFC 1035) ------------------------------------------------- */

#define DNS_PORT     53
#define DNS_HEADER   12
#define DNS_SIZE     512 /* the largest message without extensions */
#define DNS_NAME_MAX 253
#define DNS_PART_MAX 63

#define DNS_TYPE_ADDRESS   1
#define DNS_CLASS_INTERNET 1

#define DNS_FLAG_RESPONSE 0x8000
#define DNS_FLAG_RECURSE  0x0100 /* the server is to ask others if it does not know */
#define DNS_CODE_MASK     0x000F
#define DNS_CODE_NO_NAME  3

#define DNS_TIMEOUT  2000 /* milliseconds */
#define DNS_ATTEMPTS 2    /* for each server */

static unsigned get16(const uint8_t *data)
{
    return (unsigned)(data[0] << 8 | data[1]);
}

static size_t put16(uint8_t *data, unsigned value)
{
    data[0] = (uint8_t)(value >> 8);
    data[1] = (uint8_t)value;
    return 2;
}

/* Write a question. Returns its size, or 0 if the name is not possible. */
static size_t write_question(uint8_t *message, unsigned id, const char *name)
{
    size_t length = strlen(name);
    if (length > 0 && name[length - 1] == '.') /* which just means that it is complete */
        length--;
    if (length == 0 || length > DNS_NAME_MAX)
        return 0;
    memset(message, 0, DNS_HEADER);
    put16(message, id);
    put16(message + 2, DNS_FLAG_RECURSE);
    put16(message + 4, 1); /* question */
    size_t size = DNS_HEADER;
    /* Instead of dots, there is the length of each part before it. */
    for (size_t start = 0; start <= length;) {
        size_t end = start;
        while (end < length && name[end] != '.')
            end++;
        if (end == start || end - start > DNS_PART_MAX)
            return 0;
        message[size++] = (uint8_t)(end - start);
        memcpy(message + size, name + start, end - start);
        size += end - start;
        start = end + 1;
    }
    message[size++] = 0;
    size += put16(message + size, DNS_TYPE_ADDRESS);
    size += put16(message + size, DNS_CLASS_INTERNET);
    return size;
}

/* Get to the end of a name. Returns a position after the end of the message if it is damaged. */
static size_t skip_name(const uint8_t *message, size_t size, size_t position)
{
    while (position < size && message[position] != 0) {
        if (message[position] >= 0xC0) /* the rest is somewhere else */
            return position + 2;
        position += (size_t)message[position] + 1;
    }
    return position + 1;
}

/* Whether a message answers a question. That comes back unchanged at its start. */
static bool is_answer(const uint8_t *message, size_t size, const uint8_t *question,
                      size_t question_size)
{
    return size >= question_size && get16(message) == get16(question) &&
           get16(message + 2) & DNS_FLAG_RESPONSE && get16(message + 4) == 1 &&
           memcmp(message + DNS_HEADER, question + DNS_HEADER, question_size - DNS_HEADER) == 0;
}

/* Find the first address. If the name is just another one for something else, the server also sends
 * that and its address, so it does not matter whose address this is. */
static int read_answer(const uint8_t *message, size_t size, size_t position, uint32_t *address)
{
    unsigned code = get16(message + 2) & DNS_CODE_MASK;
    if (code != 0)
        return code == DNS_CODE_NO_NAME ? -ENOENT : -EHOSTUNREACH;
    for (unsigned count = get16(message + 6); count > 0; count--) {
        position = skip_name(message, size, position);
        if (position + 10 > size)
            break;
        unsigned type = get16(message + position), class = get16(message + position + 2);
        unsigned length = get16(message + position + 8);
        position += 10;
        if (position + length > size)
            break;
        if (type == DNS_TYPE_ADDRESS && class == DNS_CLASS_INTERNET && length == 4) {
            *address = get16(message + position) << 16 | get16(message + position + 2);
            return 0;
        }
        position += length;
    }
    return -ENOENT;
}

/* Ask one server once. */
static int ask(uint32_t server, const uint8_t *question, size_t question_size, uint32_t *address)
{
    int fd = open_socket(SOCKET_UDP);
    if (fd < 0)
        return fd;
    int error = connect_socket(fd, &(struct network_address){ server, DNS_PORT });
    if (!error) {
        int64_t sent = write(fd, question, question_size);
        error = sent < 0 ? (int)sent : 0;
    }
    uint64_t end = uptime() + DNS_TIMEOUT;
    while (!error) {
        uint8_t message[DNS_SIZE];
        uint64_t now = uptime(), ready;
        if (now >= end || wait_files(&fd, 1, &ready, (int64_t)(end - now)) <= 0) {
            error = -ETIMEDOUT;
            break;
        }
        int64_t size = read(fd, message, sizeof(message));
        if (size < 0) {
            error = (int)size;
        } else if (is_answer(message, (size_t)size, question, question_size)) {
            error = read_answer(message, (size_t)size, question_size, address);
            break;
        }
    }
    close(fd);
    return error;
}

/* Collect the name servers of all interfaces. */
static int get_servers(uint32_t *servers, int max)
{
    int count = 0;
    struct network_info info;
    for (unsigned i = 0; network_info(i, &info) == 1; i++) {
        for (int j = 0; j < NAME_SERVERS && count < max; j++) {
            if (info.settings.name_servers[j] != ADDRESS_ANY)
                servers[count++] = info.settings.name_servers[j];
        }
    }
    return count;
}

int find_address(const char *name, uint32_t *address)
{
    if (parse_address(name, address))
        return 0;
    if (strcmp(name, "localhost") == 0) {
        *address = ADDRESS_LOOPBACK;
        return 0;
    }
    uint8_t question[DNS_SIZE];
    uint16_t id = 0; /* hard to guess, so that nobody else can answer */
    random_bytes(&id, sizeof(id));
    size_t size = write_question(question, id, name);
    if (size == 0)
        return -ENOENT;
    uint32_t servers[8];
    int count = get_servers(servers, 8), error = -ENETUNREACH;
    for (int i = 0; i < DNS_ATTEMPTS * count; i++) {
        error = ask(servers[i % count], question, size, address);
        if (error == 0 || error == -ENOENT)
            break;
    }
    return error;
}
