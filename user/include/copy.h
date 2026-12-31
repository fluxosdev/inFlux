#pragma once

#include <influx.h>

/* Copying files and directories, for cp, mv and install. */

/* No path has room for more directories inside each other. */
#define COPY_MAX_LEVELS (PATH_MAX / 2)

/* This is large, so it should be static. The caller sets the first fields. */
struct copier {
    const char *program;   /* for error messages */
    bool with_directories; /* copy them as well, with all they contain */
    bool stop_at_error;    /* instead of going on with the next file */

    void (*progress)(size_t count); /* called for every part of a file, with its size, if not NULL */

    /* Set by copy() if something has been created or overwritten. */
    bool changed;

    /* What is being copied, and where to. */
    char source[PATH_MAX], target[PATH_MAX];
    size_t source_length, target_length;
    uint64_t target_id; /* of the directory that everything goes into */

    /* The directories that have been entered, one inside the other. */
    struct copy_level {
        int fd;                              /* -1 if it had to be closed */
        unsigned position;                   /* how many entries have been read */
        size_t source_length, target_length; /* of the paths up to here */
        bool new;                            /* the target did not exist before */
    } levels[COPY_MAX_LEVELS];
    unsigned level_count;

    char buffer[16 * 1024];
};

/* Copy a file, or a directory if that is allowed, so that it is found at `target` then. If both
 * are directories, their contents are combined. Reports what goes wrong, and returns whether
 * everything has been copied. */
bool copy(struct copier *copier, const char *source, const char *target);
