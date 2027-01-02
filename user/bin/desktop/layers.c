#include "desktop.h"

#include "abi/gpu.h"

/*
 * With a graphics card that SYS_GPU_SHOW works with, this draws the screen. Each window, the dock and
 * so on is a layer, which is a texture on the card. Only when something looks different, it is drawn
 * here, in the same way as without a card, and copied there. The card puts the layers on top of
 * each other, so that moving a window or the pointer takes almost nothing else.
 */

/* The card divides places by this, so that they are between 0 and 1, and multiplies them again. */
#define PLACE_SCALE 8192

#define MAX_QUADS 512 /* before they are drawn */

static int card = -1;
static unsigned generation = 1; /* layers from an older one have to be drawn again */
static bool has_failed;         /* since layers_begin() */

static bool is_used[GPU_MAX_TEXTURES];

static uint32_t *workshop; /* where layers are drawn, which is as large as the screen */
static struct display_mode resolution;
static int screen_scale;

static const struct area_list *shown; /* what has changed on the screen */

static struct gpu_vertex vertices[MAX_QUADS * 6];
static struct gpu_draw draws[MAX_QUADS];
static int quad_count, draw_count;

/* --- The card -------------------------------------------------------------- */

int64_t system_call(uint64_t number, uint64_t a, uint64_t b, uint64_t c, uint64_t d);
int64_t system_call_5(uint64_t number, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e);

static int64_t call_card(uint64_t number, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    return system_call_5(number, (uint64_t)card, a, b, c, d);
}

bool layers_are_used(void)
{
    return card >= 0;
}

void layers_stop(void)
{
    if (card >= 0)
        close(card); /* this also frees the textures */
    card = -1;
}

bool layers_configure(const struct display_mode *mode, uint32_t *picture, int scale)
{
    static bool has_tried; /* if it has failed once, it is not worth another try */
    struct gpu_info info;
    if (!has_tried) {
        card = (int)system_call(SYS_GPU_OPEN, (uint64_t)&info, 0, 0, 0);
        if (card >= 0 && !info.has_screen)
            layers_stop();
    }
    has_tried = true;
    if (card >= 0 && call_card(SYS_GPU_RESIZE, (uint64_t)mode->width, (uint64_t)mode->height, 0, 0))
        layers_stop();
    resolution = *mode;
    workshop = picture;
    screen_scale = scale;
    generation++;
    return card >= 0;
}

/* --- Layers ---------------------------------------------------------------- */

/* Without a texture, or with one from before, everything is drawn anyway. */
static bool has_texture(const struct screen_layer *layer)
{
    return layer->generation == generation;
}

void layer_changed(struct screen_layer *layer, struct area place, struct area area)
{
    draw_later(area);
    area = area_intersect(area, place);
    if (card < 0 || !has_texture(layer) || area.width == 0)
        return;
    area.x -= place.x;
    area.y -= place.y;
    areas_add(&layer->changed, area);
}

void layer_free(struct screen_layer *layer)
{
    if (layer->generation != 0) {
        is_used[layer->texture] = false;
        if (card >= 0)
            call_card(SYS_GPU_TEXTURE, (uint64_t)layer->texture, 0, 0, 0);
    }
    layer->generation = 0;
    layer->changed.count = 0;
}

/* Get a texture of the right size. */
static bool create(struct screen_layer *layer, struct area place)
{
    layer_free(layer);
    int number = 0;
    while (number < GPU_MAX_TEXTURES && is_used[number])
        number++;
    const struct gpu_texture texture = {
        .width = (uint32_t)(place.width * screen_scale),
        .height = (uint32_t)(place.height * screen_scale),
        .level_count = 1,
    };
    if (number == GPU_MAX_TEXTURES ||
        call_card(SYS_GPU_TEXTURE, (uint64_t)number, (uint64_t)&texture, 0, 0))
        return false;
    is_used[number] = true;
    layer->texture = number;
    layer->generation = generation;
    layer->width = place.width;
    layer->height = place.height;
    areas_add(&layer->changed, (struct area){ 0, 0, place.width, place.height });
    return true;
}

/* Draw a part of a layer and copy it to the card. It is at most as large as the screen. */
static bool update_part(const struct screen_layer *layer, struct area place, struct area part,
                        void (*draw)(const void *what, struct area area), const void *what)
{
    size_t width = (size_t)(part.width * screen_scale), height = (size_t)(part.height * screen_scale);
    if (layer->is_transparent) {
        for (size_t i = 0; i < width * height; i++)
            workshop[i] = 0xFF000000;
    }
    struct area on_screen = { place.x + part.x, place.y + part.y, part.width, part.height };
    draw_on_part(workshop, on_screen, screen_scale);
    draw(what, on_screen);
    if (layer->is_transparent) { /* what has been drawn has zeros there */
        for (size_t i = 0; i < width * height; i++)
            workshop[i] ^= 0xFF000000;
    }
    const struct gpu_update update = {
        .x = (uint32_t)(part.x * screen_scale),
        .y = (uint32_t)(part.y * screen_scale),
        .width = (uint32_t)width,
        .height = (uint32_t)height,
        .colours = workshop,
        .row = width,
    };
    return call_card(SYS_GPU_UPDATE, (uint64_t)layer->texture, (uint64_t)&update, 0, 0) == 0;
}

static bool update(struct screen_layer *layer, struct area place,
                   void (*draw)(const void *what, struct area area), const void *what)
{
    if ((!has_texture(layer) || layer->width != place.width || layer->height != place.height) &&
        !create(layer, place))
        return false;
    /* A window can be larger than the screen. */
    for (int i = 0; i < layer->changed.count; i++) {
        struct area area = area_intersect(layer->changed.areas[i],
                                          (struct area){ 0, 0, layer->width, layer->height });
        for (int y = 0; y < area.height; y += screen_height) {
            for (int x = 0; x < area.width; x += screen_width) {
                struct area part = area_intersect(area, (struct area){ area.x + x, area.y + y,
                                                                       screen_width, screen_height });
                if (!update_part(layer, place, part, draw, what))
                    return false;
            }
        }
    }
    layer->changed.count = 0;
    return true;
}

/* --- Putting them together ------------------------------------------------- */

static void draw_quads(void)
{
    if (draw_count > 0 && !has_failed &&
        call_card(SYS_GPU_DRAW, (uint64_t)draws, (uint64_t)draw_count, (uint64_t)vertices,
                  (uint64_t)quad_count * 6))
        has_failed = true;
    quad_count = draw_count = 0;
}

/* Two triangles with the part of a layer that is in an area. */
static void add_quad(const struct screen_layer *layer, struct area place, struct area area)
{
    static const int8_t corners[6][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 0, 1 }, { 1, 0 },
                                          { 1, 1 } };
    for (int i = 0; i < 6; i++) {
        int x = area.x + corners[i][0] * area.width, y = area.y + corners[i][1] * area.height;
        vertices[quad_count * 6 + i] = (struct gpu_vertex){
            .position = { (float)(x * screen_scale), (float)(y * screen_scale), 0, PLACE_SCALE },
            .colour = { 1, 1, 1, 1 },
            .texture = { (float)(x - place.x) / (float)layer->width,
                         (float)(y - place.y) / (float)layer->height, 1 },
            .fog = 1,
        };
    }
    quad_count++;
    draws[draw_count].count += 6;
}

static void start_draw(const struct screen_layer *layer)
{
    draws[draw_count] = (struct gpu_draw){
        .first = (uint32_t)quad_count * 6,
        .scale = { PLACE_SCALE, PLACE_SCALE, 0 },
        .scissor_width = (uint32_t)resolution.width,
        .scissor_height = (uint32_t)resolution.height,
        .texture = layer->texture,
        .min_filter = GPU_NEAREST,
        .mag_filter = GPU_NEAREST,
        .wrap_s = GPU_CLAMP,
        .wrap_t = GPU_CLAMP,
        .combine_colour = GPU_TEXTURE,
        .combine_alpha = GPU_TEXTURE,
        .alpha_test = GPU_ALWAYS,
        .depth_test = GPU_ALWAYS,
        .source_factor = GPU_ONE,
        .target_factor = layer->is_transparent ? GPU_ONE_MINUS_SOURCE_ALPHA : GPU_ZERO,
        .colour_mask = 0xF,
    };
}

void layers_begin(const struct area_list *areas)
{
    shown = areas;
    has_failed = false;
}

void layer_show(struct screen_layer *layer, struct area place,
                void (*draw)(const void *what, struct area area), const void *what)
{
    bool is_ready = false;
    for (int i = 0; i < shown->count && !has_failed; i++) {
        struct area area = area_intersect(shown->areas[i], place);
        if (area.width == 0)
            continue;
        if (!is_ready) {
            if (quad_count + MAX_AREAS > MAX_QUADS)
                draw_quads();
            has_failed = has_failed || !update(layer, place, draw, what);
            if (has_failed)
                return;
            start_draw(layer);
            is_ready = true;
        }
        add_quad(layer, place, area);
    }
    if (is_ready)
        draw_count++;
}

bool layers_end(const struct display_area areas[], int count, bool is_smooth)
{
    draw_quads();
    return !has_failed && call_card(SYS_GPU_SHOW, (uint64_t)display, (uint64_t)areas,
                                    (uint64_t)count, is_smooth ? GPU_SMOOTH : 0) == 0;
}
