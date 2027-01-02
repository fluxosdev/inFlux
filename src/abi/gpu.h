#pragma once

#include <stdint.h>

/*
 * Drawing triangles with the graphics card. SYS_GPU_OPEN gives a file that has an image, whose size
 * SYS_GPU_RESIZE sets, along with a depth for every pixel. SYS_GPU_DRAW draws into it, and
 * SYS_GPU_READ gets the result. Everything else happens before that, in the library for GL in
 * user/gl, which can also draw without a card.
 *
 * The desktop draws the whole screen in that way, and has the card show the image, without reading it.
 */

/* For SYS_GPU_OPEN. */
struct gpu_info {
    char name[48];
    uint64_t memory; /* bytes, on the card */
    uint32_t has_screen; /* the screen is connected to it, so SYS_GPU_SHOW works */
    uint32_t reserved;
};

#define GPU_MAX_SIZE         4096 /* the width and height of the image */
#define GPU_MAX_TEXTURE_SIZE 2048
#define GPU_MAX_PICTURE_SIZE 8192 /* the same for a texture with a single level */
#define GPU_MAX_LEVELS       12 /* from 2048 to 1 */
#define GPU_MAX_TEXTURES     1024

/* For SYS_GPU_TEXTURE, which copies it to the card. The levels are there for drawing it smaller, and
 * each has half the width and height of the one before, but at least 1. All sizes are powers of two,
 * unless there is only one level. The colours are 0xAARRGGBB, row by row. A single level can also be
 * NULL. Then the texture can contain anything until SYS_GPU_UPDATE. */
struct gpu_texture {
    uint32_t width, height; /* of the first level */
    uint32_t level_count;
    uint32_t reserved;
    const uint32_t *levels[GPU_MAX_LEVELS];
};

/* For SYS_GPU_UPDATE: new colours for a part of the first level. */
struct gpu_update {
    uint32_t x, y, width, height;
    const uint32_t *colours; /* of the part, row by row */
    uint64_t row;            /* how many colours it is from one row to the next */
};

/* For SYS_GPU_SHOW, which copies parts of the image to the same place on the screen. */
#define GPU_MAX_AREAS 64

/* Soften the corners of diagonal edges on the way. The image itself stays as it is. The colour of a
 * pixel there depends on its four neighbours. */
#define GPU_SMOOTH 1

/* SYS_GPU_DRAW takes at most this many at once. */
#define GPU_MAX_VERTICES 49152
#define GPU_MAX_DRAWS    1024

struct gpu_vertex {
    /* Where it is: x, y and z are visible from -w to w. */
    float position[4];
    float colour[4]; /* red, green, blue and alpha, from 0 to 1 */
    /* The first two are divided by the third one, for every pixel, and give the place in the
     * texture, which goes from 0 to 1. */
    float texture[3];
    float fog; /* how much is left of the colour, from 0 to 1 */
};

/* How to compare the depth of a new pixel with that of the old one, or alpha with the reference:
 * these are bits for being less, equal and greater. */
enum gpu_comparison {
    GPU_NEVER,
    GPU_LESS,
    GPU_EQUAL,
    GPU_LESS_OR_EQUAL,
    GPU_GREATER,
    GPU_NOT_EQUAL,
    GPU_GREATER_OR_EQUAL,
    GPU_ALWAYS,
    GPU_COMPARISONS,
};

enum gpu_filter {
    GPU_NEAREST,
    GPU_LINEAR,
    /* These choose the level first, and then what to do there. */
    GPU_NEAREST_IN_NEAREST_LEVEL,
    GPU_LINEAR_IN_NEAREST_LEVEL,
    GPU_NEAREST_BETWEEN_LEVELS,
    GPU_LINEAR_BETWEEN_LEVELS,
    GPU_FILTERS,
};

enum gpu_wrap {
    GPU_REPEAT,
    GPU_CLAMP, /* to the pixels at the edge */
    GPU_WRAPS,
};

/* What becomes of the colour of a pixel, f, and that of the texture there, t. This is chosen
 * separately for alpha. */
enum gpu_combination {
    GPU_FRAGMENT, /* f */
    GPU_TEXTURE,  /* t */
    GPU_MODULATE, /* f * t */
    GPU_BLEND,    /* f * (1 - t) + texture_constant * t */
    GPU_ADD,      /* f + t */
    GPU_DECAL,    /* f * (1 - alpha of t) + t * alpha of t; not for alpha */
    GPU_COMBINATIONS,
};

/* What the new colour is multiplied by, or the old one, before both are added. */
enum gpu_factor {
    GPU_ZERO,
    GPU_ONE,
    GPU_SOURCE_COLOUR, /* the new one */
    GPU_ONE_MINUS_SOURCE_COLOUR,
    GPU_SOURCE_ALPHA,
    GPU_ONE_MINUS_SOURCE_ALPHA,
    GPU_TARGET_ALPHA, /* the old one */
    GPU_ONE_MINUS_TARGET_ALPHA,
    GPU_TARGET_COLOUR,
    GPU_ONE_MINUS_TARGET_COLOUR,
    GPU_SOURCE_ALPHA_SATURATE, /* the lower one of source alpha and 1 - target alpha */
    GPU_FACTORS,
};

/* Some triangles that are drawn in the same way. */
struct gpu_draw {
    uint32_t first, count; /* vertices, where every three are a triangle */

    /* A position divided by its w becomes a place in the image, in pixels from the top left, and a
     * depth from 0 to 1. */
    float scale[3], offset[3];

    /* Nothing is drawn outside of this area, which must be within the image. */
    uint32_t scissor_x, scissor_y, scissor_width, scissor_height;

    int32_t texture; /* its number, or -1 */
    uint32_t min_filter, mag_filter; /* enum gpu_filter; the latter is one of the first two */
    uint32_t wrap_s, wrap_t;         /* enum gpu_wrap */
    uint32_t combine_colour, combine_alpha; /* enum gpu_combination */
    float texture_constant[4];

    uint32_t has_fog;
    float fog_colour[3];

    uint32_t alpha_test; /* enum gpu_comparison */
    float alpha_reference;

    uint32_t depth_test; /* enum gpu_comparison */
    uint32_t writes_depth;
    /* What is added to the depth: the first one is multiplied by how much the depth changes from one
     * pixel to the next, and the other one by the smallest difference there can be. */
    float depth_slope, depth_units;

    uint32_t source_factor, target_factor; /* enum gpu_factor; GPU_ONE and GPU_ZERO for no blending */
    uint32_t colour_mask; /* what is written: 1 for red, 2 for green, 4 for blue and 8 for alpha */
};
