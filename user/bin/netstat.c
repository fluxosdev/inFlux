#include <network.h>

/* netstat: list all sockets and connections. */

static const char *const types[] = {
    [SOCKET_TCP] = "tcp", [SOCKET_UDP] = "udp", [SOCKET_PING] = "ping",
};

static const char *const states[] = {
    [TCP_CLOSED] = "closed",           [TCP_LISTEN] = "listening",
    [TCP_SYN_SENT] = "connecting",     [TCP_SYN_RECEIVED] = "connecting",
    [TCP_ESTABLISHED] = "connected",   [TCP_FIN_WAIT_1] = "closing",
    [TCP_FIN_WAIT_2] = "half closed",  [TCP_CLOSE_WAIT] = "other side closed",
    [TCP_CLOSING] = "closing",         [TCP_LAST_ACK] = "closing",
    [TCP_TIME_WAIT] = "finished",
};

/* Write an address and port, with * for what is open. */
static void format_end(char *text, size_t size, const struct network_address *end)
{
    char address[ADDRESS_TEXT_SIZE] = "*", port[8] = "*";
    if (end->address != ADDRESS_ANY)
        format_address(address, end->address);
    if (end->port != 0)
        snprintf(port, sizeof(port), "%u", end->port);
    snprintf(text, size, "%s:%s", address, port);
}

int main(void)
{
    printf("%-4s %8s %8s  %-21s  %-21s  %s\n", "TYPE", "TO READ", "TO SEND", "LOCAL", "REMOTE",
           "STATE");
    struct socket_info info;
    int result;
    for (unsigned i = 0; (result = socket_info(i, &info)) == 1; i++) {
        char local[24], remote[24];
        format_end(local, sizeof(local), &info.local);
        format_end(remote, sizeof(remote), &info.remote);
        printf("%-4s %8lu %8lu  %-21s  %-21s  %s\n", types[info.type], info.receive_queue,
               info.send_queue, local, remote, info.type == SOCKET_TCP ? states[info.state] : "-");
    }
    if (result < 0)
        complain("netstat", "sockets", result);
    return result < 0 ? 1 : 0;
}
