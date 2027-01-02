#pragma once

#include <stdint.h>

/* What there is to know about the processes and how busy the computer is. */

#define PROCESS_NAME_SIZE 32
#define PROCESSORS_MAX    64

enum process_state {
    PROCESS_RUNNING, /* or ready to, as soon as it is its turn */
    PROCESS_WAITING, /* for input, time to pass, a disk and so on */
};

struct process_info {
    int id;
    int group;
    int parent; /* or 0 if that is the kernel, or gone */
    char name[PROCESS_NAME_SIZE]; /* the file name of the program, maybe cut off */
    enum process_state state;
    int is_essential; /* the kernel has started it, and it cannot be killed */
    uint64_t memory;   /* in bytes */
    uint64_t cpu_time; /* in milliseconds */
};

struct system_info {
    uint64_t uptime;    /* in milliseconds */
    uint64_t idle_time; /* the part of it in which there was nothing to do, on average over all
                           processors */
    uint64_t processors;
    uint64_t total_memory, free_memory; /* in bytes */
    uint64_t processor_idle_time[PROCESSORS_MAX]; /* like idle_time, for each one by itself */
    uint64_t has_gpu;       /* there is a graphics card that draws, see gpu.h */
    uint64_t gpu_busy_time; /* in milliseconds, in which it had something to do */
};
