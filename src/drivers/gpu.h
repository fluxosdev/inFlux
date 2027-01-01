#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "abi/gpu.h"

/*
 * Drawing with a graphics card, independent of the kind of card. Every open file has an image of
 * its own, and textures. This checks what programs ask for, so that drivers can rely on it, except
 * that places and colours can be any numbers, or not even be numbers.
 */

struct file;
struct gpu_card;
struct gpu_context; /* what the driver keeps for an open file */

/* What a driver implements. Only one of these is called at a time. Addresses of the program are
 * plain integers here, for the functions in mm/usercopy.h. All but the third one return 0, or
 * -EFAULT, -ENOMEM (also if there is no more on the card), or -EIO if the card does not work. */
struct gpu_operations {
    /* Get the card ready if this is the first one that is open. */
    int (*open)(struct gpu_card *card, struct gpu_context **result);
    /* Fill in everything about the card. */
    void (*describe)(struct gpu_card *card, struct gpu_info *info);
    void (*close)(struct gpu_context *context);
    /* The new image can contain anything. If this fails, there is none. */
    int (*resize)(struct gpu_context *context, unsigned width, unsigned height);
    /* Replace a texture. If this fails, or without a new one, there is none. */
    int (*set_texture)(struct gpu_context *context, unsigned number,
                       const struct gpu_texture *texture);
    /* Fails with -EINVAL if there is no such texture. */
    int (*draw)(struct gpu_context *context, const struct gpu_draw *draws, unsigned draw_count,
                uint64_t user_vertices, unsigned vertex_count);
    int (*read)(struct gpu_context *context, uint64_t user_colours);
};

struct gpu_card {
    const struct gpu_operations *operations;
};

/* Use a card from now on. Returns false if there already is one. */
bool gpu_register(struct gpu_card *card);

/* See abi/gpu.h for all of these. Opening fails with -ENODEV if there is no card. */
int gpu_open(struct gpu_info *info, struct file **result);

/* Whether this is a file from gpu_open(), as the others need. */
bool gpu_is(const struct file *file);

int gpu_resize(struct file *file, uint64_t width, uint64_t height);
int gpu_set_texture(struct file *file, uint64_t number, uint64_t user_texture);
int gpu_draw(struct file *file, uint64_t user_draws, uint64_t draw_count, uint64_t user_vertices,
             uint64_t vertex_count);
int gpu_read(struct file *file, uint64_t user_colours);
