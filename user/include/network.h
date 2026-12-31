#pragma once

#include <influx.h>

#include "abi/network.h"

/*
 * The network. A socket is a file, so read(), write(), wait_files() and close() work with it as well.
 * Unless noted otherwise, functions return a negated error number (errno.h) on failure.
 */

/* Create a socket, and choose its own address and port. The former can be ADDRESS_ANY, and the
 * latter 0 for any that is free. Without this, it gets both when they are needed. */
int open_socket(enum socket_type type);
int bind_socket(int fd, const struct network_address *local);

/* Connect to another computer, which waits until that has answered. For messages, this just sets
 * where they go to, and nothing from elsewhere is received any more. */
int connect_socket(int fd, const struct network_address *remote);

/* Wait for others to connect to a port, of which `backlog` can be there before they are accepted.
 * The second one waits for the next one and returns a socket for it. `remote` can be NULL.
 * wait_files() tells whether there is one already. */
int listen_socket(int fd, int backlog);
int accept_socket(int fd, struct network_address *remote);

/* Send or receive a message. The address can be NULL. What does not fit into the buffer is lost. */
int64_t send_to(int fd, const void *buffer, size_t count, const struct network_address *target);
int64_t receive_from(int fd, void *buffer, size_t count, struct network_address *source);

/* Tell the other side of a connection that nothing more will be sent. */
int shutdown_socket(int fd);

/* Describe the sockets, or the network interfaces, one by one, counted from 0. Return 1, or 0 if
 * there are no more. */
int socket_info(unsigned index, struct socket_info *info);
int network_info(unsigned index, struct network_info *info);

/* Change the settings of an interface. For NETWORK_DHCP and NETWORK_OFF, only the mode matters.
 * Fails with -ENODEV if there is none with this name, with -EPERM if it is the loopback interface,
 * and with -EINVAL if the addresses do not make sense. */
int configure_network(const char *name, const struct network_settings *settings);

/* Read a number up to `max`, or an address such as 10.0.2.15. Return false if it is none. */
bool parse_number(const char *text, uint32_t max, uint32_t *number);
bool parse_address(const char *text, uint32_t *address);

#define ADDRESS_TEXT_SIZE 16

/* Write an address into a buffer of ADDRESS_TEXT_SIZE characters, and return that. */
char *format_address(char *text, uint32_t address);

/* Find the address of a computer. `name` can also be an address already. Otherwise, this asks the
 * name servers, and fails with -ENOENT if there is no such name, with -ENETUNREACH if there is no
 * name server, with -ETIMEDOUT if none answers, or with -EHOSTUNREACH if they cannot find out. */
int find_address(const char *name, uint32_t *address);
