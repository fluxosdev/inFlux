#include "svg.h"

/*
 * Filters in SVG files, which change what has been drawn: mostly shadows, and things that are not
 * sharp. A filter has several steps, each of which makes a new picture of one or two others.
 *
 * Left out are textures and light, which are rare. A step that is not known changes nothing.
 */

#define MAX_RADIUS 500 /* in pixels */

enum { BLUE, GREEN, RED, OPACITY, PARTS };

/* A picture in the area of the filter. The colours are multiplied by the opacity. */
struct image {
    struct image *next; /* an older one */
    struct svg_text name;
    uint16_t (*pixels)[PARTS];
    bool is_linear;     /* numbers stand for an amount of light, and not for what it looks like */
};

static struct {
    struct svg_area area;
    size_t width, height, count;
    struct svg_view view;
    struct svg_matrix matrix;   /* from the coordinates of the lengths in the steps to pixels */
    struct image *images;       /* the newest one is the first */
    struct image source, source_opacity;
} filter;

static float light[256]; /* for each part of a colour: how much light that is, as a part of 1 */

static float limit(float number)
{
    return !(number > 0) ? 0 : number > 1 ? 1 : number;
}

static float from_light(float amount)
{
    return amount <= 0.0031308f ? amount * 12.92f : 1.055f * powf(amount, 1 / 2.4f) - 0.055f;
}

static float to_light(float part)
{
    return part <= 0.04045f ? part / 12.92f : powf((part + 0.055f) / 1.055f, 2.4f);
}

static void start_light(void)
{
    if (light[255] > 0)
        return;
    for (int i = 0; i < 256; i++)
        light[i] = to_light((float)i / 255);
}

/* --- Pictures ------------------------------------------------------------------ */

static void get_pixels(struct image *image)
{
    image->pixels = svg_grow(NULL, 0, filter.count * sizeof(*image->pixels));
}

static void free_pixels(struct image *image)
{
    svg_free(image->pixels);
    image->pixels = NULL;
}

/* Get the parts of a pixel from 0 to 1, and not multiplied by the opacity. */
static void load(const struct image *image, size_t i, float parts[PARTS])
{
    const uint16_t *pixel = image->pixels[i];
    float opacity = pixel[OPACITY];
    parts[OPACITY] = opacity / 65535;
    for (int part = 0; part < OPACITY; part++)
        parts[part] = opacity > 0 ? (float)pixel[part] / opacity : 0;
}

static void store(struct image *image, size_t i, const float parts[PARTS])
{
    float opacity = limit(parts[OPACITY]) * 65535;
    for (int part = 0; part < OPACITY; part++)
        image->pixels[i][part] = (uint16_t)(limit(parts[part]) * opacity + 0.5f);
    image->pixels[i][OPACITY] = (uint16_t)(opacity + 0.5f);
}

/* Make the numbers stand for light, or for what it looks like. */
static void convert(struct image *image, bool is_linear)
{
    if (image->is_linear == is_linear)
        return;
    image->is_linear = is_linear;
    uint16_t before[PARTS] = { 0 }, after[PARTS] = { 0 }; /* the next pixel is often the same */
    for (size_t i = 0; i < filter.count; i++) {
        uint16_t *pixel = image->pixels[i];
        if (pixel[RED] + pixel[GREEN] + pixel[BLUE] == 0)
            continue;
        if (memcmp(pixel, before, sizeof(before)) != 0) {
            float parts[PARTS];
            memcpy(before, pixel, sizeof(before));
            load(image, i, parts);
            for (int part = 0; part < OPACITY; part++)
                parts[part] = is_linear ? to_light(parts[part]) : from_light(parts[part]);
            store(image, i, parts);
            memcpy(after, pixel, sizeof(after));
        }
        memcpy(pixel, after, sizeof(after));
    }
}

static void load_layer(const struct svg_layer *layer, bool is_linear)
{
    struct image *image = &filter.source;
    *image = (struct image){ .is_linear = is_linear };
    get_pixels(image);
    for (size_t y = 0; y < filter.height; y++) {
        const uint32_t *row = layer->pixels + ((size_t)filter.area.top + y) *
                                                  (size_t)svg_canvas.width + filter.area.left;
        for (size_t x = 0; x < filter.width; x++) {
            uint32_t colour = row[x], opacity = colour >> 24;
            uint16_t *pixel = image->pixels[y * filter.width + x];
            for (int part = 0; part < OPACITY && opacity > 0; part++) {
                uint32_t value = colour >> (8 * part) & 0xFF;
                if (is_linear)
                    pixel[part] = (uint16_t)(light[value * 255 / opacity] * (float)opacity * 257);
                else
                    pixel[part] = (uint16_t)(value * 257);
            }
            pixel[OPACITY] = (uint16_t)(opacity * 257);
        }
    }
}

static void store_layer(struct svg_layer *layer, struct image *image)
{
    memset(layer->pixels, 0, (size_t)svg_canvas.width * (size_t)svg_canvas.height *
                                 sizeof(uint32_t));
    layer->used = filter.area;
    convert(image, false);
    for (size_t i = 0; i < filter.count; i++) {
        uint32_t colour = 0;
        for (int part = 0; part < PARTS; part++)
            colour |= ((uint32_t)image->pixels[i][part] * 255 + 32767) / 65535 << (8 * part);
        layer->pixels[((size_t)filter.area.top + i / filter.width) * (size_t)svg_canvas.width +
                      (size_t)filter.area.left + i % filter.width] = colour;
    }
}

/* Find the picture that an attribute refers to. */
static struct image *get_input(const struct svg_node *step, const char *attribute, bool is_linear)
{
    struct svg_text name = svg_trim(svg_attribute(step, attribute));
    struct image *image = filter.images ? filter.images : &filter.source;
    if (svg_text_is(name, "sourcegraphic")) {
        image = &filter.source;
    } else if (svg_text_is(name, "sourcealpha")) {
        image = &filter.source_opacity;
        if (!image->pixels) {
            get_pixels(image);
            image->is_linear = is_linear;
            for (size_t i = 0; i < filter.count; i++)
                image->pixels[i][OPACITY] = filter.source.pixels[i][OPACITY];
        }
    } else if (name.length > 0) {
        for (struct image *other = filter.images; other; other = other->next) {
            if (other->name.length == name.length &&
                memcmp(other->name.start, name.start, name.length) == 0) {
                image = other;
                break;
            }
        }
    }
    convert(image, is_linear);
    return image;
}

/* Whether one of the steps from this one on refers to a result. */
static bool is_needed(const struct svg_node *step, struct svg_text name)
{
    static const char *const attributes[] = { "in", "in2" };
    for (; step && name.length > 0; step = step->next) {
        for (int i = 0; i < 2; i++) {
            struct svg_text other = svg_trim(svg_attribute(step, attributes[i]));
            if (other.length == name.length && memcmp(other.start, name.start, name.length) == 0)
                return true;
        }
        if (step->first && is_needed(step->first, name))
            return true;
    }
    return false;
}

/* --- Not being sharp ------------------------------------------------------------------ */

/* Work on a row or column: `step` is how far it is from one pixel to the next. */
static void blur_line(uint16_t (*pixels)[PARTS], size_t count, size_t step, float amount,
                      float (*line)[PARTS])
{
    float (*other)[PARTS] = line + count;
    bool is_empty = true;
    for (size_t i = 0; i < count; i++) {
        for (int part = 0; part < PARTS; part++)
            line[i][part] = pixels[i * step][part];
        is_empty &= pixels[i * step][OPACITY] == 0;
    }
    if (is_empty)
        return;
    if (amount < 3) { /* with the real weights */
        float weights[10], sum = 0;
        int radius = (int)(amount * 3 + 0.99f);
        for (int i = 0; i <= radius; i++) {
            weights[i] = expf(-(float)(i * i) / (2 * amount * amount));
            sum += i > 0 ? 2 * weights[i] : weights[i];
        }
        memset(other, 0, count * sizeof(*other));
        for (int i = 0; i < (int)count; i++) {
            if (line[i][OPACITY] == 0)
                continue;
            for (int j = -radius; j <= radius; j++) {
                float weight = weights[j < 0 ? -j : j] / sum;
                for (int part = 0; part < PARTS && i + j >= 0 && i + j < (int)count; part++)
                    other[i + j][part] += line[i][part] * weight;
            }
        }
        line = other;
    } else { /* three times the average of many pixels is almost the same */
        int size = (int)(amount * 1.87997f + 0.5f); /* 3 * sqrt(2 * pi) / 4 */
        for (int time = 0; time < 3; time++) {
            /* If the number is even, the first two are half a pixel too far in both directions. */
            bool is_even = size % 2 == 0;
            int all = size + (is_even && time == 2), before = size / 2 - (is_even && time == 1);
            float (*from)[PARTS] = time == 1 ? other : line;
            float (*to)[PARTS] = time == 1 ? line : other;
            float sums[PARTS] = { 0 };
            for (int i = before - all + 1; i < (int)count; i++) {
                int added = i - before + all - 1, removed = i - before - 1;
                for (int part = 0; part < PARTS; part++) {
                    sums[part] += added < (int)count ? from[added][part] : 0;
                    sums[part] -= removed >= 0 ? from[removed][part] : 0;
                    if (i >= 0)
                        to[i][part] = sums[part] / (float)all;
                }
            }
        }
        line = other;
    }
    for (size_t i = 0; i < count; i++) {
        for (int part = 0; part < PARTS; part++) {
            float value = line[i][part] + 0.5f;
            pixels[i * step][part] = (uint16_t)(value < 0 ? 0 : value > 65535 ? 65535 : value);
        }
    }
}

static void blur(struct image *image, float across, float down)
{
    size_t longest = filter.width > filter.height ? filter.width : filter.height;
    float (*line)[PARTS] = svg_grow(NULL, 0, 2 * longest * sizeof(*line));
    across = across > MAX_RADIUS ? MAX_RADIUS : across;
    down = down > MAX_RADIUS ? MAX_RADIUS : down;
    for (size_t y = 0; y < filter.height && across > 0.05f && !svg_is_late(); y++)
        blur_line(image->pixels + y * filter.width, filter.width, 1, across, line);
    for (size_t x = 0; x < filter.width && down > 0.05f && !svg_is_late(); x++)
        blur_line(image->pixels + x, filter.height, filter.width, down, line);
    svg_free(line);
}

/* --- Steps with one picture ------------------------------------------------------------- */

static void copy(struct image *to, const struct image *from)
{
    memcpy(to->pixels, from->pixels, filter.count * sizeof(*to->pixels));
}

static void offset(struct image *to, const struct image *from, float x, float y)
{
    const struct svg_matrix *m = &filter.matrix;
    float right = floorf(m->a * x + m->c * y + 0.5f), below = floorf(m->b * x + m->d * y + 0.5f);
    if (!(fabsf(right) < (float)filter.width) || !(fabsf(below) < (float)filter.height))
        return;
    int across = (int)right, down = (int)below, width = (int)filter.width;
    int start = across > 0 ? across : 0, end = across < 0 ? width + across : width;
    for (int i = 0; i < (int)filter.height; i++) {
        int old = i - down;
        if (old >= 0 && old < (int)filter.height)
            memcpy(to->pixels + i * width + start, from->pixels + old * width + start - across,
                   (size_t)(end - start) * sizeof(*to->pixels));
    }
}

static void flood(struct image *to, const struct svg_style *style)
{
    float parts[PARTS];
    for (int part = 0; part < PARTS; part++) {
        float value = (float)(style->flood_colour >> (8 * part) & 0xFF) / 255;
        parts[part] = part < OPACITY && to->is_linear ? to_light(value) : value;
    }
    parts[OPACITY] *= style->flood_opacity;
    store(to, 0, parts);
    for (size_t i = 1; i < filter.count; i++)
        memcpy(to->pixels[i], to->pixels[0], sizeof(*to->pixels));
}

static void colour_matrix(struct image *to, const struct image *from, const struct svg_node *step)
{
    struct svg_text type = svg_attribute(step, "type"), values = svg_attribute(step, "values");
    float m[20] = { 0 }; /* rows for red, green, blue and opacity */
    for (int i = 0; i < 4; i++)
        m[i * 6] = 1;
    if (svg_text_is(type, "saturate") || svg_text_is(type, "huerotate")) {
        static const float parts[3] = { 0.213f, 0.715f, 0.072f };
        static const float turned[9] = { -0.213f, -0.715f, 0.928f, 0.143f, 0.14f, -0.283f,
                                         -0.787f, 0.715f, 0.072f };
        bool is_turn = svg_text_is(type, "huerotate");
        float amount = is_turn ? 0 : 1;
        svg_number(&values, &amount);
        float cosine = is_turn ? cosf(amount * (float)(M_PI / 180)) : amount;
        float sine = is_turn ? sinf(amount * (float)(M_PI / 180)) : 0;
        for (int i = 0; i < 9; i++) {
            float same = i % 4 == 0 ? 1 : 0;
            m[i / 3 * 5 + i % 3] = parts[i % 3] + cosine * (same - parts[i % 3]) + sine * turned[i];
        }
    } else if (svg_text_is(type, "luminancetoalpha")) {
        memset(m, 0, sizeof(m));
        m[15] = 0.2125f;
        m[16] = 0.7154f;
        m[17] = 0.0721f;
    } else {
        float numbers[20];
        int count = 0;
        while (count < 20 && svg_number(&values, &numbers[count]))
            count++;
        if (count == 20)
            memcpy(m, numbers, sizeof(m));
    }
    for (size_t i = 0; i < filter.count; i++) {
        float in[PARTS], out[PARTS];
        load(from, i, in);
        for (int row = 0; row < 4; row++) {
            const float *n = m + row * 5;
            out[row == 3 ? OPACITY : RED - row] = n[0] * in[RED] + n[1] * in[GREEN] +
                                                  n[2] * in[BLUE] + n[3] * in[OPACITY] + n[4];
        }
        store(to, i, out);
    }
}

static float transfer(const struct svg_node *function, const float *table, int count, float value)
{
    struct svg_text type = svg_attribute(function, "type");
    if (count > 0 && svg_text_is(type, "table")) {
        int i = (int)(value * (float)(count - 1));
        return i >= count - 1 ? table[count - 1]
                              : table[i] + (value * (float)(count - 1) - (float)i) *
                                               (table[i + 1] - table[i]);
    }
    if (count > 0 && svg_text_is(type, "discrete")) {
        int i = (int)(value * (float)count);
        return table[i < count ? i : count - 1];
    }
    if (svg_text_is(type, "linear"))
        return value * svg_fraction(svg_attribute(function, "slope"), 1) +
               svg_fraction(svg_attribute(function, "intercept"), 0);
    if (svg_text_is(type, "gamma"))
        return svg_fraction(svg_attribute(function, "amplitude"), 1) *
                   powf(value, svg_fraction(svg_attribute(function, "exponent"), 1)) +
               svg_fraction(svg_attribute(function, "offset"), 0);
    return value;
}

static void transfer_components(struct image *to, const struct image *from,
                                const struct svg_node *step)
{
    static const char *const names[PARTS] = { "fefuncb", "fefuncg", "fefuncr", "fefunca" };
    static float results[PARTS][256];
    for (int part = 0; part < PARTS; part++) {
        for (int i = 0; i < 256; i++)
            results[part][i] = (float)i / 255;
        for (const struct svg_node *child = step->first; child; child = child->next) {
            float table[32];
            int count = 0;
            struct svg_text values = svg_attribute(child, "tablevalues");
            if (!svg_text_is(child->name, names[part]))
                continue;
            while (count < 32 && svg_number(&values, &table[count]))
                count++;
            for (int i = 0; i < 256; i++)
                results[part][i] = limit(transfer(child, table, count, (float)i / 255));
        }
    }
    for (size_t i = 0; i < filter.count; i++) {
        float parts[PARTS];
        load(from, i, parts);
        for (int part = 0; part < PARTS; part++)
            parts[part] = results[part][(int)(limit(parts[part]) * 255 + 0.5f)];
        store(to, i, parts);
    }
}

/* Make everything thicker or thinner: each pixel gets the highest or lowest number around it. */
static void change_thickness(struct image *image, const struct svg_node *step)
{
    struct svg_text radius = svg_attribute(step, "radius");
    bool is_thicker = svg_text_is(svg_attribute(step, "operator"), "dilate");
    float across = 0, down;
    svg_number(&radius, &across);
    if (!svg_number(&radius, &down))
        down = across;
    float scale = svg_scale(filter.matrix);
    int radii[2] = { (int)(limit(across * scale / MAX_RADIUS) * MAX_RADIUS),
                     (int)(limit(down * scale / MAX_RADIUS) * MAX_RADIUS) };
    size_t longest = filter.width > filter.height ? filter.width : filter.height;
    uint16_t (*line)[PARTS] = svg_grow(NULL, 0, longest * sizeof(*line));
    for (int way = 0; way < 2; way++) {
        size_t rows = way == 0 ? filter.height : filter.width, next = way == 0 ? filter.width : 1;
        size_t step_size = way == 0 ? 1 : filter.width;
        int count = (int)(way == 0 ? filter.width : filter.height), most = radii[way];
        for (size_t row = 0; row < rows && most > 0 && !svg_is_late(); row++) {
            uint16_t (*pixels)[PARTS] = image->pixels + row * next;
            for (int i = 0; i < count; i++)
                memcpy(line[i], pixels[(size_t)i * step_size], sizeof(*line));
            for (int i = 0; i < count; i++) {
                for (int part = 0; part < PARTS; part++) {
                    uint16_t found = line[i][part];
                    for (int j = i - most; j <= i + most; j++) {
                        uint16_t other = j < 0 || j >= count ? 0 : line[j][part];
                        if (is_thicker ? other > found : other < found)
                            found = other;
                    }
                    pixels[(size_t)i * step_size][part] = found;
                }
            }
        }
    }
    svg_free(line);
}

/* --- Steps with two pictures -------------------------------------------------------------- */

static void put_above(struct image *to, const struct image *from)
{
    for (size_t i = 0; i < filter.count; i++) {
        uint32_t rest = 65535u - from->pixels[i][OPACITY];
        for (int part = 0; part < PARTS; part++) {
            uint32_t value = from->pixels[i][part] +
                             (uint32_t)(((uint64_t)to->pixels[i][part] * rest + 32767) / 65535);
            to->pixels[i][part] = (uint16_t)(value > 65535 ? 65535 : value);
        }
    }
}

static void composite(struct image *to, const struct image *a, const struct image *b,
                      const struct svg_node *step)
{
    static const char *const names[] = { "over", "in", "out", "atop", "xor", "lighter",
                                         "arithmetic" };
    struct svg_text name = svg_attribute(step, "operator");
    float k1 = svg_fraction(svg_attribute(step, "k1"), 0);
    float k2 = svg_fraction(svg_attribute(step, "k2"), 0);
    float k3 = svg_fraction(svg_attribute(step, "k3"), 0);
    float k4 = svg_fraction(svg_attribute(step, "k4"), 0);
    int kind = 0;
    for (int i = 0; i < 7; i++)
        kind = svg_text_is(name, names[i]) ? i : kind;
    for (size_t i = 0; i < filter.count; i++) {
        float above = (float)a->pixels[i][OPACITY] / 65535;
        float below = (float)b->pixels[i][OPACITY] / 65535;
        /* How much is taken of each. */
        float first = kind == 1 || kind == 3 ? below : kind == 2 || kind == 4 ? 1 - below : 1;
        float second = kind == 1 || kind == 2 ? 0 : kind == 5 ? 1 : 1 - above;
        float most = 65535;
        for (int part = OPACITY; part >= 0; part--) {
            float x = a->pixels[i][part], y = b->pixels[i][part];
            float value = kind == 6 ? k1 * x * y / 65535 + k2 * x + k3 * y + k4 * 65535
                                    : x * first + y * second;
            value = !(value > 0) ? 0 : value > most ? most : value;
            to->pixels[i][part] = (uint16_t)(value + 0.5f);
            if (part == OPACITY)
                most = value; /* no colour can be more than that */
        }
    }
}

static void blend_images(struct image *to, const struct image *a, const struct image *b,
                         const struct svg_node *step)
{
    int mode = svg_blend_mode(svg_attribute(step, "mode"));
    copy(to, b);
    if (mode == 0) {
        put_above(to, a);
        return;
    }
    for (size_t i = 0; i < filter.count; i++) {
        float above[PARTS], below[PARTS];
        load(a, i, above);
        load(b, i, below);
        float one = above[OPACITY], two = below[OPACITY], all = one + two - one * two;
        if (one <= 0 || all <= 0)
            continue;
        for (int part = 0; part < OPACITY; part++)
            above[part] = (one * (1 - two) * above[part] + two * (1 - one) * below[part] +
                           one * two * svg_blend(mode, above[part], below[part])) / all;
        above[OPACITY] = all;
        store(to, i, above);
    }
}

/* --- All steps ------------------------------------------------------------------------------ */

static void get_blur(const struct svg_node *step, float *across, float *down)
{
    const struct svg_matrix *m = &filter.matrix;
    struct svg_text amounts = svg_attribute(step, "stddeviation");
    *across = svg_text_is(step->name, "fedropshadow") ? 2 : 0;
    svg_number(&amounts, across);
    if (!svg_number(&amounts, down))
        *down = *across;
    *across *= sqrtf(m->a * m->a + m->b * m->b);
    *down *= sqrtf(m->c * m->c + m->d * m->d);
}

static void do_step(const struct svg_node *step, const struct svg_style *style, struct image *to)
{
    struct svg_text name = step->name;
    bool is_linear = to->is_linear;
    struct image *from = get_input(step, "in", is_linear);
    float across, down;
    float x = svg_fraction(svg_attribute(step, "dx"), svg_text_is(name, "fedropshadow") ? 2 : 0);
    float y = svg_fraction(svg_attribute(step, "dy"), svg_text_is(name, "fedropshadow") ? 2 : 0);
    if (svg_text_is(name, "fegaussianblur")) {
        get_blur(step, &across, &down);
        copy(to, from);
        blur(to, across, down);
    } else if (svg_text_is(name, "feoffset")) {
        offset(to, from, x, y);
    } else if (svg_text_is(name, "feflood")) {
        flood(to, style);
    } else if (svg_text_is(name, "femerge")) {
        for (const struct svg_node *child = step->first; child; child = child->next) {
            if (svg_text_is(child->name, "femergenode"))
                put_above(to, get_input(child, "in", is_linear));
        }
    } else if (svg_text_is(name, "fecomposite")) {
        composite(to, from, get_input(step, "in2", is_linear), step);
    } else if (svg_text_is(name, "feblend")) {
        blend_images(to, from, get_input(step, "in2", is_linear), step);
    } else if (svg_text_is(name, "fecolormatrix")) {
        colour_matrix(to, from, step);
    } else if (svg_text_is(name, "fecomponenttransfer")) {
        transfer_components(to, from, step);
    } else if (svg_text_is(name, "femorphology")) {
        copy(to, from);
        change_thickness(to, step);
    } else if (svg_text_is(name, "fedropshadow")) {
        struct image colour = { .is_linear = is_linear };
        get_blur(step, &across, &down);
        offset(to, from, x, y);
        blur(to, across, down);
        get_pixels(&colour);
        flood(&colour, style);
        for (size_t i = 0; i < filter.count; i++) {
            uint64_t opacity = to->pixels[i][OPACITY];
            for (int part = 0; part < PARTS; part++)
                to->pixels[i][part] = (uint16_t)(colour.pixels[i][part] * opacity / 65535);
        }
        free_pixels(&colour);
        put_above(to, from);
    } else if (!svg_text_is(name, "feimage") && !svg_text_is(name, "feturbulence") &&
               !svg_text_is(name, "fespecularlighting")) {
        copy(to, from);
    }
}

/* The pixels from one corner of a rectangle to the opposite one, within the canvas. */
static struct svg_area area_of(struct svg_matrix matrix, float x, float y, float width,
                               float height)
{
    float left = 1e9f, top = 1e9f, right = -1e9f, bottom = -1e9f;
    for (int i = 0; i < 4; i++) {
        float px = x + (i % 2 ? width : 0), py = y + (i / 2 ? height : 0);
        float to_x = matrix.a * px + matrix.c * py + matrix.e;
        float to_y = matrix.b * px + matrix.d * py + matrix.f;
        left = fminf(left, to_x);
        right = fmaxf(right, to_x);
        top = fminf(top, to_y);
        bottom = fmaxf(bottom, to_y);
    }
    float columns = (float)svg_canvas.width, rows = (float)svg_canvas.height;
    return (struct svg_area){ (int)floorf(limit(left / columns) * columns + 0.01f),
                              (int)floorf(limit(top / rows) * rows + 0.01f),
                              (int)ceilf(limit(right / columns) * columns - 0.01f),
                              (int)ceilf(limit(bottom / rows) * rows - 0.01f) };
}

/* A step can be for a part of the area. */
static void cut(struct image *image, const struct svg_node *step, const struct svg_style *style,
                struct svg_matrix matrix, struct svg_view view)
{
    static const char *const names[] = { "x", "y", "width", "height" };
    bool has_some = false;
    for (int i = 0; i < 4; i++)
        has_some |= svg_attribute(step, names[i]).length > 0;
    struct svg_matrix back;
    if (!has_some || !svg_invert(matrix, &back))
        return;
    float left = back.a * (float)filter.area.left + back.c * (float)filter.area.top + back.e;
    float top = back.b * (float)filter.area.left + back.d * (float)filter.area.top + back.f;
    float right = back.a * (float)filter.area.right + back.c * (float)filter.area.bottom + back.e;
    float bottom = back.b * (float)filter.area.right + back.d * (float)filter.area.bottom + back.f;
    struct svg_area area = area_of(matrix, svg_size(step, "x", style, view, SVG_ACROSS, left),
                                   svg_size(step, "y", style, view, SVG_DOWN, top),
                                   svg_size(step, "width", style, view, SVG_ACROSS, right - left),
                                   svg_size(step, "height", style, view, SVG_DOWN, bottom - top));
    for (size_t i = 0; i < filter.count; i++) {
        int x = filter.area.left + (int)(i % filter.width);
        int y = filter.area.top + (int)(i / filter.width);
        if (x < area.left || x >= area.right || y < area.top || y >= area.bottom)
            memset(image->pixels[i], 0, sizeof(*image->pixels));
    }
}

void svg_filter(const struct svg_node *node, struct svg_layer *layer, struct svg_view view,
                struct svg_matrix matrix, const struct svg_matrix *units)
{
    struct svg_style first = svg_first_style();
    struct svg_style *style = svg_grow(NULL, 0, 2 * sizeof(*style));
    style[0] = svg_style(node, &first, view);
    bool is_own = svg_text_is(svg_attribute(node, "filterunits"), "userspaceonuse");
    struct svg_matrix around = is_own || !units ? matrix : svg_multiply(matrix, *units);
    struct svg_view size = is_own || !units ? view : (struct svg_view){ 1, 1 };
    start_light();
    memset(&filter, 0, sizeof(filter));
    filter.area = area_of(around,
                          svg_size(node, "x", style, size, SVG_ACROSS, -0.1f * size.width),
                          svg_size(node, "y", style, size, SVG_DOWN, -0.1f * size.height),
                          svg_size(node, "width", style, size, SVG_ACROSS, 1.2f * size.width),
                          svg_size(node, "height", style, size, SVG_DOWN, 1.2f * size.height));
    if (filter.area.left >= filter.area.right || filter.area.top >= filter.area.bottom) {
        layer->used = (struct svg_area){ 0 };
        svg_free(style);
        return;
    }
    filter.width = (size_t)(filter.area.right - filter.area.left);
    filter.height = (size_t)(filter.area.bottom - filter.area.top);
    filter.count = filter.width * filter.height;
    filter.view = view;
    filter.matrix = matrix;
    if (units && svg_text_is(svg_attribute(node, "primitiveunits"), "objectboundingbox")) {
        filter.matrix = svg_multiply(matrix, *units);
        filter.view = (struct svg_view){ 1, 1 };
    }
    load_layer(layer, style[0].filters_light);
    for (const struct svg_node *step = node->first; step && !svg_is_late(); step = step->next) {
        if (!svg_starts_with(step->name, "fe"))
            continue;
        style[1] = svg_style(step, &style[0], view);
        struct image *image = svg_get(sizeof(*image));
        get_pixels(image);
        image->is_linear = style[1].filters_light;
        image->name = svg_trim(svg_attribute(step, "result"));
        do_step(step, &style[1], image);
        cut(image, step, style, filter.matrix, filter.view);
        for (struct image **link = &filter.images; *link;) {
            struct image *old = *link;
            if (is_needed(step->next, old->name)) {
                link = &old->next;
                continue;
            }
            free_pixels(old);
            *link = old->next;
        }
        image->next = filter.images;
        filter.images = image;
    }
    if (filter.images) {
        store_layer(layer, filter.images);
    } else {
        memset(layer->pixels, 0, (size_t)svg_canvas.width * (size_t)svg_canvas.height *
                                     sizeof(uint32_t));
        layer->used = (struct svg_area){ 0 };
    }
    for (struct image *image = filter.images; image; image = image->next)
        free_pixels(image);
    free_pixels(&filter.source);
    free_pixels(&filter.source_opacity);
    svg_free(style);
}
