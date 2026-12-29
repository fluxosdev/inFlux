#pragma once

struct file;

/*
 * Create a pipe: what is written to one end can be read from the other, in the same order.
 *
 * Reading waits while the pipe is empty, and gives 0 once nobody has the other end open any
 * more. Writing waits while it is full, and fails with -EPIPE once nobody can read it any more.
 * Up to PIPE_ATOMIC bytes are written in one piece, even if several processes write at the same
 * time. Returns 0 or a negated error number.
 */
int pipe_open(struct file **read_end, struct file **write_end);
