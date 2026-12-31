#pragma once

#include <stdbool.h>
#include <stddef.h>

struct file;

/* The most bytes that can wait in one direction, along with a bit of management for each message.
 * There is room for several of the largest ones. */
#define CHANNEL_SIZE 0x50000

/*
 * Create a channel: two files, where what is written to one can be read from the other. Unlike with
 * pipes this works in both directions, and in whole messages. Each write is one, of up to
 * MAX_TRANSFER bytes, and each read gets one, or -EINVAL if that does not fit into the buffer.
 *
 * Using the program's end waits as it does with a pipe, and gives the same results once the other
 * one is closed. The end of the server never waits, but gives -EAGAIN instead, so a program that
 * does not do its part cannot hold up the others. Returns 0 or a negated error number.
 */
int channel_open(struct file **server, struct file **program);
