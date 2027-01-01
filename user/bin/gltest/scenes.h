#pragma once

#include <stddef.h>

#define SCENE_SIZE 256 /* the width and height of the image */
#define MAX_PROBES 6

/* A picture that uses some functions of GL. */
struct scene {
    const char *name;
    void (*draw)(void);
    /* How many pixels may differ by more than a little between two implementations, in thousandths.
     * They are those at edges, where it depends on the smallest details of the calculation. */
    int tolerance;
    /* What some pixels must look like: where they are, from the bottom left, and 0xRRGGBB. */
    int probe_count;
    struct {
        int x, y;
        unsigned colour;
    } probes[MAX_PROBES];
};

extern const struct scene scenes[];
extern const int scene_count;
