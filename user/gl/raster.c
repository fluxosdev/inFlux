/* For the functions of SSE. They come with one for memory, which needs a stdlib.h. */
#define _MM_MALLOC_H_INCLUDED
#include <emmintrin.h>

#include "internal.h"

/*
 * Drawing triangles without a graphics card. This does the same as one, so what the vertices and the
 * state mean is explained in abi/gpu.h.
 *
 * Colours are vectors of four numbers, in the order in which they are in memory: blue, green, red
 * and alpha.
 */

typedef __m128 vector;

#define SUBPIXELS  256 /* the grid for the corners has this many positions between two pixels */
#define DEPTH_ONE  0xFFFFFF

/* Of a triangle after cutting off what is outside of six planes. Usually there are 9 at most, as each
 * plane adds one. But if all corners are nearly on a plane, rounding can put them on its two sides in
 * turn, and then it makes 4, 6, 9, 13, 19 and 28 of them. */
#define MAX_CORNERS 28

static inline vector spread(float value)
{
    return _mm_set1_ps(value);
}

static inline vector mix(vector a, vector b, float share)
{
    return _mm_add_ps(a, _mm_mul_ps(_mm_sub_ps(b, a), spread(share)));
}

/* The other one of two vectors for alpha. */
static inline vector with_alpha(vector colour, vector alpha)
{
    const vector mask = _mm_castsi128_ps(_mm_set_epi32(-1, 0, 0, 0));
    return _mm_or_ps(_mm_andnot_ps(mask, colour), _mm_and_ps(mask, alpha));
}

static inline vector spread_alpha(vector colour)
{
    return _mm_shuffle_ps(colour, colour, _MM_SHUFFLE(3, 3, 3, 3));
}

static inline vector limit(vector colour)
{
    return _mm_min_ps(_mm_max_ps(colour, _mm_setzero_ps()), spread(1));
}

static inline vector unpack(uint32_t colour)
{
    const __m128i zero = _mm_setzero_si128();
    __m128i bytes = _mm_cvtsi32_si128((int)colour);
    __m128i words = _mm_unpacklo_epi16(_mm_unpacklo_epi8(bytes, zero), zero);
    return _mm_mul_ps(_mm_cvtepi32_ps(words), spread(1.0f / 255));
}

static inline uint32_t pack(vector colour)
{
    __m128i words = _mm_cvtps_epi32(_mm_mul_ps(colour, spread(255)));
    words = _mm_packs_epi32(words, words);
    return (uint32_t)_mm_cvtsi128_si32(_mm_packus_epi16(words, words));
}

/* Red, green, blue and alpha in the order for vectors. */
static vector load_colour(const float colour[4])
{
    return _mm_set_ps(colour[3], colour[0], colour[1], colour[2]);
}

/* The largest whole number that is not above this. */
static inline int round_down(float value)
{
    int whole = _mm_cvttss_si32(_mm_set_ss(value));
    return whole - ((float)whole > value);
}

/* --- Textures -------------------------------------------------------------- */

struct sampler {
    const struct texture *texture;
    int last_level;
    bool needs_level; /* the size on the screen matters */
    uint32_t min_filter, mag_filter;
    uint32_t wrap_s, wrap_t;
};

static inline int wrap(int position, int size, uint32_t mode)
{
    if (mode == GPU_REPEAT)
        return position & (size - 1);
    return position < 0 ? 0 : position >= size ? size - 1 : position;
}

static vector sample_level(const struct sampler *sampler, int number, bool is_linear, float s,
                           float t)
{
    const struct level *level = &sampler->texture->levels[number];
    float x = s * (float)level->width, y = t * (float)level->height;
    if (!is_linear) {
        int column = wrap(round_down(x), level->width, sampler->wrap_s);
        int row = wrap(round_down(y), level->height, sampler->wrap_t);
        return unpack(level->colours[row * level->width + column]);
    }
    x -= 0.5f;
    y -= 0.5f;
    int left = round_down(x), top = round_down(y);
    float share_x = x - (float)left, share_y = y - (float)top;
    int right = wrap(left + 1, level->width, sampler->wrap_s);
    int bottom = wrap(top + 1, level->height, sampler->wrap_t);
    left = wrap(left, level->width, sampler->wrap_s);
    top = wrap(top, level->height, sampler->wrap_t);
    const uint32_t *upper = level->colours + top * level->width;
    const uint32_t *lower = level->colours + bottom * level->width;
    return mix(mix(unpack(upper[left]), unpack(upper[right]), share_x),
               mix(unpack(lower[left]), unpack(lower[right]), share_x), share_y);
}

/* The logarithm to base 2. An error of 0.001 is not visible here. */
static inline float quick_log2(float value)
{
    union { float f; int32_t i; } bits = { .f = value };
    int exponent = (bits.i >> 23) - 127;
    bits.i = (bits.i & 0x7FFFFF) | 0x3F800000;
    float m = bits.f;
    return (float)exponent - 2.153620718f +
           m * (3.047884161f + m * (-1.051875031f + m * 0.158248767f));
}

/* `size` is the square of how many pixels of the texture there are for one on the screen. */
static vector sample(const struct sampler *sampler, float s, float t, float size)
{
    bool is_smaller = sampler->needs_level && size > 1;
    uint32_t filter = is_smaller || !sampler->needs_level ? sampler->min_filter
                                                          : sampler->mag_filter;
    if (filter <= GPU_LINEAR)
        return sample_level(sampler, 0, filter == GPU_LINEAR, s, t);

    float level = quick_log2(size) / 2;
    bool is_linear = filter == GPU_LINEAR_IN_NEAREST_LEVEL || filter == GPU_LINEAR_BETWEEN_LEVELS;
    if (level >= (float)sampler->last_level)
        return sample_level(sampler, sampler->last_level, is_linear, s, t);
    if (filter == GPU_NEAREST_IN_NEAREST_LEVEL || filter == GPU_LINEAR_IN_NEAREST_LEVEL)
        return sample_level(sampler, (int)(level + 0.5f), is_linear, s, t);
    int whole = level > 0 ? (int)level : 0;
    float share = level > 0 ? level - (float)whole : 0;
    return mix(sample_level(sampler, whole, is_linear, s, t),
               sample_level(sampler, whole + 1, is_linear, s, t), share);
}

/* What becomes of the colour of a pixel, f, with that of the texture, t. */
static inline vector combine(uint32_t how, vector f, vector t, vector constant)
{
    switch (how) {
    case GPU_TEXTURE: return t;
    case GPU_MODULATE: return _mm_mul_ps(f, t);
    case GPU_BLEND:
        return _mm_add_ps(_mm_mul_ps(f, _mm_sub_ps(spread(1), t)), _mm_mul_ps(constant, t));
    case GPU_ADD: return _mm_min_ps(_mm_add_ps(f, t), spread(1));
    case GPU_DECAL: {
        vector alpha = spread_alpha(t);
        return _mm_add_ps(_mm_mul_ps(f, _mm_sub_ps(spread(1), alpha)), _mm_mul_ps(t, alpha));
    }
    default: return f;
    }
}

/* --- Pixels ---------------------------------------------------------------- */

static inline bool compare(uint32_t how, uint32_t a, uint32_t b)
{
    return how & (a < b ? GPU_LESS : a == b ? GPU_EQUAL : GPU_GREATER);
}

/* Multiplying with w and dividing by it again can change the last digits, but 1 still has to be equal
 * to 1. */
static inline bool compare_alpha(uint32_t how, float a, float b)
{
    const float tolerance = 1e-5f;
    return how & (a < b - tolerance ? GPU_LESS : a > b + tolerance ? GPU_GREATER : GPU_EQUAL);
}

static inline vector get_factor(uint32_t name, vector source, vector target)
{
    vector one = spread(1);
    switch (name) {
    case GPU_ZERO: return _mm_setzero_ps();
    case GPU_SOURCE_COLOUR: return source;
    case GPU_ONE_MINUS_SOURCE_COLOUR: return _mm_sub_ps(one, source);
    case GPU_SOURCE_ALPHA: return spread_alpha(source);
    case GPU_ONE_MINUS_SOURCE_ALPHA: return _mm_sub_ps(one, spread_alpha(source));
    case GPU_TARGET_ALPHA: return spread_alpha(target);
    case GPU_ONE_MINUS_TARGET_ALPHA: return _mm_sub_ps(one, spread_alpha(target));
    case GPU_TARGET_COLOUR: return target;
    case GPU_ONE_MINUS_TARGET_COLOUR: return _mm_sub_ps(one, target);
    case GPU_SOURCE_ALPHA_SATURATE:
        return with_alpha(_mm_min_ps(spread_alpha(source), _mm_sub_ps(one, spread_alpha(target))),
                          one);
    default: return one;
    }
}

/* --- Triangles ------------------------------------------------------------- */

/* A corner, with all that changes from one to another. */
struct corner {
    vector position;
    vector colour;
    vector texture; /* s, t, q and fog */
};

/* The same as it is needed for the pixels: everything but the depth is divided by w. */
struct projected {
    int64_t x, y; /* in parts of a pixel */
    double depth;
    float inverse; /* 1 / w */
    vector colour, texture;
};

/* What all triangles of a call have in common. */
struct painter {
    const struct gpu_draw *draw;
    struct sampler sampler;
    vector texture_constant, fog_colour;
    uint32_t keep_mask; /* the bits of the old colour that stay */
    bool is_blended;
    bool is_plain; /* the colour of a pixel only depends on that of the corners */
};

/* A value that changes evenly: at the first corner, and how much with each pixel. */
struct slope {
    vector start, x, y;
};

/* 1 / (twice the area) times the distances of two corners from the first one. */
struct gradient {
    double x1, y1, x2, y2;
};

static struct slope find_slope(const struct gradient *g, vector a, vector b, vector c)
{
    vector ab = _mm_sub_ps(b, a), ac = _mm_sub_ps(c, a);
    return (struct slope){
        .start = a,
        .x = _mm_sub_ps(_mm_mul_ps(ab, spread((float)g->y2)), _mm_mul_ps(ac, spread((float)g->y1))),
        .y = _mm_sub_ps(_mm_mul_ps(ac, spread((float)g->x1)), _mm_mul_ps(ab, spread((float)g->x2))),
    };
}

static inline vector slope_at(const struct slope *slope, float x, float y)
{
    return _mm_add_ps(slope->start, _mm_add_ps(_mm_mul_ps(slope->x, spread(x)),
                                               _mm_mul_ps(slope->y, spread(y))));
}

static uint32_t round_depth(double depth)
{
    return depth <= 0 ? 0 : depth >= 1 ? DEPTH_ONE : (uint32_t)(depth * DEPTH_ONE + 0.5);
}

/* An edge: the value is not negative for the pixels on its right side. */
struct edge {
    int64_t value; /* at the first pixel of the current row */
    int64_t step_x, step_y;
};

/* Pixels exactly on an edge belong to a triangle if that is on the left or the top. So if two
 * triangles share the edge, exactly one of them draws them. */
static struct edge make_edge(const struct projected *a, const struct projected *b, int64_t x,
                             int64_t y)
{
    int64_t dx = b->x - a->x, dy = b->y - a->y;
    bool is_included = dy < 0 || (dy == 0 && dx > 0);
    return (struct edge){
        .value = dx * (y - a->y) - dy * (x - a->x) - !is_included,
        .step_x = -dy * SUBPIXELS,
        .step_y = dx * SUBPIXELS,
    };
}

/* Limit a row of `*end` pixels to those on the right side of an edge. */
static void cut_row(const struct edge *edge, int64_t *start, int64_t *end)
{
    if (edge->step_x > 0) {
        if (edge->value < 0) {
            int64_t first = (-edge->value + edge->step_x - 1) / edge->step_x;
            if (first > *start)
                *start = first;
        }
    } else if (edge->value < 0) {
        *end = 0;
    } else if (edge->step_x < 0) {
        int64_t count = edge->value / -edge->step_x + 1;
        if (count < *end)
            *end = count;
    }
}

/* How the size of a texture on the screen follows from the numbers for s, t and q. */
static float texture_size(const struct painter *painter, const struct slope *slope, vector value,
                          float s, float t)
{
    const struct level *level = &painter->sampler.texture->levels[0];
    float v[4], x[4], y[4];
    _mm_storeu_ps(v, value);
    _mm_storeu_ps(x, slope->x);
    _mm_storeu_ps(y, slope->y);
    float width = (float)level->width / v[2], height = (float)level->height / v[2];
    float s_x = (x[0] - s * x[2]) * width, t_x = (x[1] - t * x[2]) * height;
    float s_y = (y[0] - s * y[2]) * width, t_y = (y[1] - t * y[2]) * height;
    float along_x = s_x * s_x + t_x * t_x, along_y = s_y * s_y + t_y * t_y;
    return along_x > along_y ? along_x : along_y;
}

static void draw_triangle(const struct painter *painter, const struct projected *a,
                          const struct projected *b, const struct projected *c)
{
    const struct gpu_draw *draw = painter->draw;
    int64_t area = (b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y);
    if (area == 0)
        return;
    if (area < 0) {
        const struct projected *other = b;
        b = c;
        c = other;
        area = -area;
    }

    /* The pixels whose centres can be inside. */
    int64_t left = b->x < a->x ? b->x : a->x, right = b->x > a->x ? b->x : a->x;
    int64_t top = b->y < a->y ? b->y : a->y, bottom = b->y > a->y ? b->y : a->y;
    left = c->x < left ? c->x : left;
    right = c->x > right ? c->x : right;
    top = c->y < top ? c->y : top;
    bottom = c->y > bottom ? c->y : bottom;
    int64_t first_x = (left + SUBPIXELS / 2 - 1) >> 8, first_y = (top + SUBPIXELS / 2 - 1) >> 8;
    int64_t end_x = (right + SUBPIXELS / 2) >> 8, end_y = (bottom + SUBPIXELS / 2) >> 8;
    if (first_x < draw->scissor_x)
        first_x = draw->scissor_x;
    if (first_y < draw->scissor_y)
        first_y = draw->scissor_y;
    if (end_x > draw->scissor_x + draw->scissor_width)
        end_x = draw->scissor_x + draw->scissor_width;
    if (end_y > draw->scissor_y + draw->scissor_height)
        end_y = draw->scissor_y + draw->scissor_height;
    if (first_x >= end_x || first_y >= end_y)
        return;

    int64_t centre_x = first_x * SUBPIXELS + SUBPIXELS / 2;
    int64_t centre_y = first_y * SUBPIXELS + SUBPIXELS / 2;
    struct edge edges[3] = { make_edge(a, b, centre_x, centre_y),
                             make_edge(b, c, centre_x, centre_y),
                             make_edge(c, a, centre_x, centre_y) };

    double scale = (double)SUBPIXELS / (double)area;
    struct gradient gradient = {
        .x1 = (double)(b->x - a->x) * scale,
        .y1 = (double)(b->y - a->y) * scale,
        .x2 = (double)(c->x - a->x) * scale,
        .y2 = (double)(c->y - a->y) * scale,
    };
    double depth_x = (b->depth - a->depth) * gradient.y2 - (c->depth - a->depth) * gradient.y1;
    double depth_y = (c->depth - a->depth) * gradient.x1 - (b->depth - a->depth) * gradient.x2;
    double depth_start = a->depth;
    if (draw->depth_slope != 0 || draw->depth_units != 0)
        depth_start += fmax(fabs(depth_x), fabs(depth_y)) * draw->depth_slope +
                       draw->depth_units / DEPTH_ONE;
    struct slope colours = find_slope(&gradient, a->colour, b->colour, c->colour);
    struct slope texture = find_slope(&gradient, a->texture, b->texture, c->texture);
    struct slope inverses = find_slope(&gradient, spread(a->inverse), spread(b->inverse),
                                       spread(c->inverse));

    /* If the colour is the same everywhere, there is no need to find it again for each pixel. Its
     * value at any corner is that divided by w. */
    vector first = _mm_div_ps(a->colour, spread(a->inverse));
    bool is_constant = false;
    uint32_t constant = 0;
    if (painter->is_plain) {
        vector second = _mm_div_ps(b->colour, spread(b->inverse));
        vector third = _mm_div_ps(c->colour, spread(c->inverse));
        const vector tolerance = spread(1e-5f), sign = spread(-0.0f);
        vector far = _mm_or_ps(
            _mm_cmpgt_ps(_mm_andnot_ps(sign, _mm_sub_ps(first, second)), tolerance),
            _mm_cmpgt_ps(_mm_andnot_ps(sign, _mm_sub_ps(first, third)), tolerance));
        is_constant = _mm_movemask_ps(far) == 0;
        constant = pack(limit(first));
    }
    uint32_t keep_mask = painter->keep_mask;
    bool is_solid = is_constant && !painter->is_blended && keep_mask == 0 &&
                    draw->alpha_test == GPU_ALWAYS;

    for (int64_t y = first_y; y < end_y; y++) {
        int64_t start = 0, end = end_x - first_x;
        for (int i = 0; i < 3; i++) {
            cut_row(&edges[i], &start, &end);
            edges[i].value += edges[i].step_y;
        }
        if (start >= end)
            continue;
        size_t row = (size_t)y * (size_t)gl.width + (size_t)first_x;
        uint32_t *pixels = gl.colours + row, *depths = gl.depths + row;
        double from_y = (double)y + 0.5 - (double)a->y / SUBPIXELS;
        double from_x = (double)first_x + 0.5 - (double)a->x / SUBPIXELS;
        double row_depth = depth_start + from_x * depth_x + from_y * depth_y;
        if (is_solid && draw->depth_test == GPU_ALWAYS && (depth_x == 0 || !draw->writes_depth)) {
            uint32_t depth = round_depth(row_depth);
            for (int64_t x = start; x < end; x++)
                pixels[x] = constant;
            for (int64_t x = start; x < end && draw->writes_depth; x++)
                depths[x] = depth;
            continue;
        }

        for (int64_t x = start; x < end; x++) {
            uint32_t depth = round_depth(row_depth + (double)x * depth_x);
            if (!compare(draw->depth_test, depth, depths[x]))
                continue;
            if (is_solid) {
                pixels[x] = constant;
                if (draw->writes_depth)
                    depths[x] = depth;
                continue;
            }

            vector colour = first;
            if (!is_constant) {
                float dx = (float)(from_x + (double)x), dy = (float)from_y;
                float w = 1 / _mm_cvtss_f32(slope_at(&inverses, dx, dy));
                colour = limit(_mm_mul_ps(slope_at(&colours, dx, dy), spread(w)));
                if (!painter->is_plain) {
                    vector place = slope_at(&texture, dx, dy);
                    if (painter->sampler.texture) {
                        float parts[4];
                        _mm_storeu_ps(parts, place);
                        float s = parts[0] / parts[2], t = parts[1] / parts[2];
                        float size = painter->sampler.needs_level
                                   ? texture_size(painter, &texture, place, s, t) : 1;
                        vector texel = sample(&painter->sampler, s, t, size);
                        colour = with_alpha(
                            combine(draw->combine_colour, colour, texel, painter->texture_constant),
                            combine(draw->combine_alpha, colour, texel, painter->texture_constant));
                    }
                    if (draw->has_fog) {
                        float left_over =
                            _mm_cvtss_f32(_mm_shuffle_ps(place, place, _MM_SHUFFLE(3, 3, 3, 3))) * w;
                        left_over = left_over > 1 ? 1 : left_over > 0 ? left_over : 0;
                        colour = with_alpha(mix(painter->fog_colour, colour, left_over), colour);
                    }
                }
            }

            if (draw->alpha_test != GPU_ALWAYS) {
                float alpha = _mm_cvtss_f32(spread_alpha(colour));
                if (!compare_alpha(draw->alpha_test, alpha, draw->alpha_reference))
                    continue;
            }
            if (draw->writes_depth)
                depths[x] = depth;
            if (painter->is_blended) {
                vector old = unpack(pixels[x]);
                colour = limit(_mm_add_ps(
                    _mm_mul_ps(colour, get_factor(draw->source_factor, colour, old)),
                    _mm_mul_ps(old, get_factor(draw->target_factor, colour, old))));
            }
            pixels[x] = (pack(colour) & ~keep_mask) | (pixels[x] & keep_mask);
        }
    }
}

/* --- Corners --------------------------------------------------------------- */

/* How far a corner is inside of one of the planes around what is visible. */
static float distance(const struct corner *corner, int plane)
{
    float position[4];
    _mm_storeu_ps(position, corner->position);
    float value = position[plane / 2];
    return position[3] + (plane & 1 ? value : -value);
}

/* Cut off the part of a polygon that is outside of one plane. Returns how many corners are left. */
static int cut_polygon(const struct corner *corners, int count, int plane, struct corner *result)
{
    int left = 0;
    for (int i = 0; i < count; i++) {
        const struct corner *corner = &corners[i], *next = &corners[(i + 1) % count];
        float from = distance(corner, plane), to = distance(next, plane);
        if (from >= 0)
            result[left++] = *corner;
        if ((from >= 0) == (to >= 0))
            continue;
        /* Always go the same way, so that the triangle on the other side of this edge gets exactly
         * the same place. */
        if (from < 0) {
            const struct corner *other = corner;
            corner = next;
            next = other;
            float swapped = from;
            from = to;
            to = swapped;
        }
        float share = from / (from - to);
        result[left++] = (struct corner){
            .position = mix(corner->position, next->position, share),
            .colour = mix(corner->colour, next->colour, share),
            .texture = mix(corner->texture, next->texture, share),
        };
    }
    return left;
}

/* Find the place in the image. Returns false if there is none. */
static bool project(const struct gpu_draw *draw, const struct corner *corner,
                    struct projected *result)
{
    float position[4];
    _mm_storeu_ps(position, corner->position);
    if (!(position[3] > 0))
        return false;
    float inverse = 1 / position[3];
    float x = position[0] * inverse * draw->scale[0] + draw->offset[0];
    float y = position[1] * inverse * draw->scale[1] + draw->offset[1];
    if (!isfinite(inverse) || !(fabsf(x) < 100000) || !(fabsf(y) < 100000))
        return false;
    result->x = _mm_cvtss_si32(_mm_set_ss(x * SUBPIXELS));
    result->y = _mm_cvtss_si32(_mm_set_ss(y * SUBPIXELS));
    result->depth = (double)position[2] * inverse * draw->scale[2] + draw->offset[2];
    result->inverse = inverse;
    result->colour = _mm_mul_ps(corner->colour, spread(inverse));
    result->texture = _mm_mul_ps(corner->texture, spread(inverse));
    return true;
}

static struct painter make_painter(const struct gpu_draw *draw, const struct texture *texture)
{
    struct painter painter = {
        .draw = draw,
        .texture_constant = load_colour(draw->texture_constant),
        .fog_colour = _mm_set_ps(0, draw->fog_colour[0], draw->fog_colour[1], draw->fog_colour[2]),
        .is_blended = draw->source_factor != GPU_ONE || draw->target_factor != GPU_ZERO,
        .is_plain = !texture && !draw->has_fog,
    };
    static const uint8_t shifts[4] = { 16, 8, 0, 24 };
    for (int i = 0; i < 4; i++)
        if (!(draw->colour_mask & 1u << i))
            painter.keep_mask |= 0xFFu << shifts[i];
    if (texture)
        painter.sampler = (struct sampler){
            .texture = texture,
            .last_level = texture->usable_levels - 1,
            .needs_level = draw->min_filter != draw->mag_filter,
            .min_filter = draw->min_filter,
            .mag_filter = draw->mag_filter,
            .wrap_s = draw->wrap_s,
            .wrap_t = draw->wrap_t,
        };
    return painter;
}

void gl_rasterize(const struct gpu_draw *draw, const struct texture *texture,
                  const struct gpu_vertex *vertices)
{
    struct painter painter = make_painter(draw, texture);
    for (uint32_t i = draw->first; i + 2 < draw->first + draw->count; i += 3) {
        struct corner buffers[2][MAX_CORNERS];
        int outside_all = 0x3F, outside_any = 0;
        for (int j = 0; j < 3; j++) {
            const struct gpu_vertex *vertex = &vertices[i + (uint32_t)j];
            buffers[0][j] = (struct corner){
                .position = _mm_loadu_ps(vertex->position),
                .colour = load_colour(vertex->colour),
                .texture = _mm_loadu_ps(vertex->texture), /* and fog, which comes after it */
            };
            int outside = 0;
            for (int plane = 0; plane < 6; plane++)
                if (!(distance(&buffers[0][j], plane) >= 0))
                    outside |= 1 << plane;
            outside_all &= outside;
            outside_any |= outside;
        }
        if (outside_all)
            continue;

        struct corner *corners = buffers[0], *other = buffers[1];
        int count = 3;
        for (int plane = 0; plane < 6 && count >= 3; plane++) {
            if (!(outside_any & 1 << plane))
                continue;
            count = cut_polygon(corners, count, plane, other);
            struct corner *swapped = corners;
            corners = other;
            other = swapped;
        }

        struct projected projected[MAX_CORNERS];
        bool is_visible = count >= 3;
        for (int j = 0; j < count && is_visible; j++)
            is_visible = project(draw, &corners[j], &projected[j]);
        for (int j = 1; j + 1 < count && is_visible; j++)
            draw_triangle(&painter, &projected[0], &projected[j], &projected[j + 1]);
    }
}
