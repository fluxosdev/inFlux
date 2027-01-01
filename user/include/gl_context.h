#pragma once

#include <influx.h>

/*
 * The part of GL that is special to inFlux: it draws an image in memory, which the program then puts
 * wherever it wants. With a graphics card that inFlux knows, that one does the work, and otherwise
 * the processor. There is one image in each program. Functions return a negated error number
 * (errno.h) on failure.
 */

enum gl_renderer {
    GL_ANY_RENDERER, /* the graphics card if there is one, or else the processor */
    GL_PROCESSOR,
    GL_CARD, /* fails with -ENODEV if there is none */
};

/* This has to come before everything else. The width and height can be up to 4096. */
int gl_start(int width, int height, enum gl_renderer renderer);

/* Change the size of the image, whose contents are undefined afterwards. If this fails, there is
 * no image any more, but it can be tried again with another size. */
int gl_resize(int width, int height);

/* Finish drawing and get the image, row by row from the top, with colours like 0xAARRGGBB. It stays
 * the same until this is called again. Returns NULL if there is no image. */
const uint32_t *gl_image(void);

/* The graphics card has failed for good while drawing. From then on, the processor does it, but what
 * has been drawn in this image is lost. */
bool gl_card_failed(void);

/* Forget everything. */
void gl_stop(void);
