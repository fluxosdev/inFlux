#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "abi/gpu.h"

/*
 * Drawing with a graphics card, independent of the kind of card. Every open file has an image of
 * its own, and textures. This checks what programs ask for, so that drivers can rely on it, except
 * that places and colours can be any numbers, or not even be numbers.
 */

struct display_area;
struct file;
struct screen_picture;
struct gpu_card;
struct gpu_context; /* what the driver keeps for an open file */

/* What a driver implements. Only one of these is called at a time, except for the last one.
 * Addresses of the program are plain integers here, for the functions in mm/usercopy.h. Those with
 * an int return 0, or -EFAULT, -ENOMEM (also if there is no more on the card), or -EIO if the card
 * does not work. */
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
    /* Replace a part of a texture. Fails with -EINVAL if there is no such part. */
    int (*update_texture)(struct gpu_context *context, unsigned number,
                          const struct gpu_update *update);
    /* Copy parts of the image to the screen, which are within both. Fails with -ENODEV if the card
     * does not have the picture of the screen in its memory. */
    int (*show)(struct gpu_context *context, const struct screen_picture *screen,
                const struct display_area *areas, unsigned count, bool is_smooth);
    /* Wait until the card has done everything. */
    void (*finish)(struct gpu_card *card);
    /* Whether it has not. This is called by an interrupt handler. */
    bool (*is_busy)(const struct gpu_card *card);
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
int gpu_update_texture(struct file *file, uint64_t number, uint64_t user_update);
int gpu_show(struct file *file, uint64_t user_areas, uint64_t count, uint64_t flags);

/* Wait until everything that programs have shown is on the screen. */
void gpu_finish(void);

/* Whether there is a card, and in how many ticks of the timer it has been busy. */
bool gpu_is_there(void);
uint64_t gpu_busy_ticks(void);

/* Called for every tick, by the interrupt handler. */
void gpu_tick(void);
