#include "svg.h"

/*
 * Filling what is within lines. Each row of pixels is split into several thin ones, for which it is
 * exact how much of each pixel is filled. So the edges are smooth.
 */

#define THIN_ROWS  16 /* in a row of pixels */
#define MAX_NUMBER 1e6f

struct svg_canvas svg_canvas;

static struct edge {
    double x, step;  /* where it is in its first thin row, and how far it moves with each */
    int top, bottom; /* in thin rows */
    int direction;   /* 1 or -1 */
    int next;        /* another one that starts in the same row of pixels, or -1 */
} *edges;
static int edge_count, edge_room;
static int *first_edges; /* for each row of pixels, or -1 */
static int first_row, last_row;
static float *changes;   /* how much more is filled in a pixel than in the one before */
static uint8_t *filled;  /* how much of each pixel in the row */
static uint32_t *colours;

/* Those that cross the current thin row. */
static struct crossing {
    double x;
    int edge;
} *active;
static int active_count, active_room;

void svg_fill_start(int width, int height)
{
    svg_canvas = (struct svg_canvas){ width, height, NULL, NULL };
    edges = NULL;
    active = NULL;
    edge_count = edge_room = active_count = active_room = 0;
    first_edges = svg_get((size_t)height * sizeof(*first_edges));
    for (int i = 0; i < height; i++)
        first_edges[i] = -1;
    first_row = height;
    last_row = -1;
    changes = svg_get(((size_t)width + 2) * sizeof(*changes));
    filled = svg_get((size_t)width);
    colours = svg_get((size_t)width * sizeof(*colours));
}

static float limit(float number)
{
    return !(number > -MAX_NUMBER) ? -MAX_NUMBER : number > MAX_NUMBER ? MAX_NUMBER : number;
}

void svg_add_line(struct svg_point from, struct svg_point to)
{
    double y = (double)limit(from.y) * THIN_ROWS, end = (double)limit(to.y) * THIN_ROWS;
    double x = limit(from.x), end_x = limit(to.x);
    int direction = 1;
    if (y > end) {
        double other = y;
        y = end, end = other;
        other = x;
        x = end_x, end_x = other;
        direction = -1;
    }
    int top = (int)ceil(y - 0.5), bottom = (int)ceil(end - 0.5);
    int most = svg_canvas.height * THIN_ROWS;
    top = top < 0 ? 0 : top;
    bottom = bottom > most ? most : bottom;
    if (top >= bottom)
        return;
    if (edge_count == edge_room) {
        int room = edge_room ? 2 * edge_room : 1024;
        edges = svg_grow(edges, (size_t)edge_count * sizeof(*edges), (size_t)room * sizeof(*edges));
        edge_room = room;
    }
    int row = top / THIN_ROWS, last = (bottom - 1) / THIN_ROWS;
    double step = (end_x - x) / (end - y);
    edges[edge_count] = (struct edge){ x + (top + 0.5 - y) * step, step, top, bottom, direction,
                                       first_edges[row] };
    first_edges[row] = edge_count++;
    first_row = row < first_row ? row : first_row;
    last_row = last > last_row ? last : last_row;
}

/* Sort them from left to right. Most already are, as they were so in the last row. */
static void sort_active(bool has_new)
{
    static const int gaps[] = { 3001, 701, 301, 132, 57, 23, 10, 4, 1 };
    for (int g = has_new && active_count > 16 ? 0 : 8; g < 9; g++) {
        int gap = gaps[g];
        for (int i = gap; i < active_count; i++) {
            struct crossing moved = active[i];
            int j = i;
            for (; j >= gap && active[j - gap].x > moved.x; j -= gap)
                active[j] = active[j - gap];
            active[j] = moved;
        }
    }
}

/* Fill a part of a thin row. */
static void fill_span(double from, double to, int *left, int *right)
{
    int width = svg_canvas.width;
    from = from < 0 ? 0 : from;
    to = to > width ? width : to;
    if (from >= to)
        return;
    int start = (int)from, end = (int)to;
    float inside = (float)(from - start), after = (float)(to - end);
    changes[start] += 1 - inside;
    changes[start + 1] += inside;
    changes[end] -= 1 - after;
    changes[end + 1] -= after;
    *left = start < *left ? start : *left;
    end = end < width ? end + 1 : width;
    *right = end > *right ? end : *right;
}

static void add_active(int row)
{
    for (int i = first_edges[row]; i >= 0; i = edges[i].next) {
        if (active_count == active_room) {
            int room = active_room ? 2 * active_room : 256;
            active = svg_grow(active, (size_t)active_count * sizeof(*active),
                              (size_t)room * sizeof(*active));
            active_room = room;
        }
        active[active_count++] = (struct crossing){ edges[i].x, i };
    }
}

/* Find out how much is filled of each pixel in a row, from *left to *right. */
static void fill_row(int row, bool is_even_odd, int *left, int *right)
{
    *left = svg_canvas.width;
    *right = 0;
    bool has_new = first_edges[row] >= 0;
    add_active(row);
    first_edges[row] = -1;
    for (int thin = row * THIN_ROWS; thin < (row + 1) * THIN_ROWS; thin++) {
        int kept = 0;
        for (int i = 0; i < active_count; i++) {
            const struct edge *edge = &edges[active[i].edge];
            if (edge->bottom <= thin)
                continue;
            active[kept] = active[i];
            /* Those that start later are at their first position until then. */
            active[kept++].x = edge->x + (thin > edge->top ? thin - edge->top : 0) * edge->step;
        }
        active_count = kept;
        sort_active(has_new && thin == row * THIN_ROWS);
        int inside = 0;
        double start = 0;
        for (int i = 0; i < active_count; i++) {
            const struct edge *edge = &edges[active[i].edge];
            if (edge->top > thin)
                continue;
            bool was_inside = is_even_odd ? inside % 2 != 0 : inside != 0;
            inside += edge->direction;
            bool is_inside = is_even_odd ? inside % 2 != 0 : inside != 0;
            if (!was_inside && is_inside)
                start = active[i].x;
            else if (was_inside && !is_inside)
                fill_span(start, active[i].x, left, right);
        }
    }
    float sum = 0;
    for (int x = *left; x < *right; x++) {
        sum += changes[x];
        changes[x] = 0;
        int part = (int)(sum * (255.0f / THIN_ROWS) + 0.5f);
        filled[x] = (uint8_t)(part < 0 ? 0 : part > 255 ? 255 : part);
    }
    if (*right > 0)
        changes[*right] = changes[*right + 1] = 0;
}

/* Get ready for other lines. */
static void forget_lines(void)
{
    for (int row = first_row; row <= last_row; row++)
        first_edges[row] = -1;
    edge_count = active_count = 0;
    first_row = svg_canvas.height;
    last_row = -1;
}

/* --- What it is filled with ----------------------------------------------------------- */

static uint32_t multiply(uint32_t colour, uint32_t opacity)
{
    if (opacity == 255)
        return colour;
    uint32_t a = (colour & 0xFF00FF) * opacity + 0x800080;
    uint32_t b = (colour >> 8 & 0xFF00FF) * opacity + 0x800080;
    a = (a + (a >> 8 & 0xFF00FF)) >> 8 & 0xFF00FF;
    b = (b + (b >> 8 & 0xFF00FF)) & 0xFF00FF00;
    return a | b;
}

static uint32_t step_at(const struct svg_source *source, float at)
{
    if (!(at > -1e6f) || at > 1e6f)
        at = at > 0 ? 1 : 0;
    if (source->spread == SVG_REPEAT) {
        at -= floorf(at);
    } else if (source->spread == SVG_REFLECT) {
        at = fabsf(at - 2 * floorf((at + 1) / 2));
    }
    at = at < 0 ? 0 : at > 1 ? 1 : at;
    return source->steps[(int)(at * (SVG_STEPS - 1) + 0.5f)];
}

/* How far a point is from the focus to the circle. Returns false if it is outside of the cone. */
static bool radial_position(const struct svg_source *source, float x, float y, float *at)
{
    float fx = source->focus_x, fy = source->focus_y, dx = x - fx, dy = y - fy;
    if (fx == 0 && fy == 0) {
        *at = sqrtf(x * x + y * y);
        return true;
    }
    float a = dx * dx + dy * dy, b = fx * dx + fy * dy, c = fx * fx + fy * fy - 1;
    float inside = b * b - a * c;
    if (a == 0 || inside < 0) {
        *at = 0;
        return a == 0;
    }
    /* The line from the focus through the point meets the circle after so many times its length. */
    float times = (-b + sqrtf(inside)) / a;
    *at = times > 0 ? 1 / times : 0;
    return times > 0;
}

static uint32_t pixel_at(const struct svg_source *source, int x, int y)
{
    if (source->repeats) {
        x %= source->width;
        y %= source->height;
        x += x < 0 ? source->width : 0;
        y += y < 0 ? source->height : 0;
    } else { /* only what is inside of the picture is filled, so this is just for its edges */
        x = x < 0 ? 0 : x >= source->width ? source->width - 1 : x;
        y = y < 0 ? 0 : y >= source->height ? source->height - 1 : y;
    }
    return source->pixels[(size_t)y * (size_t)source->width + (size_t)x];
}

/* Something between four pixels. */
static uint32_t picture_at(const struct svg_source *source, float x, float y)
{
    x = limit(x) - 0.5f;
    y = limit(y) - 0.5f;
    float left = floorf(x), top = floorf(y);
    uint32_t across = (uint32_t)((x - left) * 255 + 0.5f);
    uint32_t down = (uint32_t)((y - top) * 255 + 0.5f);
    int i = (int)left, j = (int)top;
    uint32_t a = pixel_at(source, i, j);
    if (!across && !down)
        return a;
    uint32_t b = pixel_at(source, i + 1, j), c = pixel_at(source, i, j + 1);
    uint32_t d = pixel_at(source, i + 1, j + 1), result = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        uint32_t above = (a >> shift & 0xFF) * (255 - across) + (b >> shift & 0xFF) * across;
        uint32_t below = (c >> shift & 0xFF) * (255 - across) + (d >> shift & 0xFF) * across;
        result |= (above * (255 - down) + below * down + 32512) / 65025 << shift;
    }
    return result;
}

/* Get the colours for a part of a row. */
static void find_colours(const struct svg_source *source, int y, int left, int right)
{
    const struct svg_matrix *m = &source->matrix;
    for (int x = left; x < right; x++) {
        if (!filled[x])
            continue;
        float px = (float)x + 0.5f, py = (float)y + 0.5f, at;
        float sx = m->a * px + m->c * py + m->e, sy = m->b * px + m->d * py + m->f;
        if (source->kind == SVG_LINEAR)
            colours[x] = step_at(source, sx);
        else if (source->kind == SVG_RADIAL)
            colours[x] = radial_position(source, sx, sy, &at) ? step_at(source, at) : 0;
        else
            colours[x] = picture_at(source, sx, sy);
    }
}

static void use_area(struct svg_area *used, int left, int right, int y)
{
    if (used->left >= used->right) {
        *used = (struct svg_area){ left, y, right, y + 1 };
        return;
    }
    used->left = left < used->left ? left : used->left;
    used->right = right > used->right ? right : used->right;
    used->top = y < used->top ? y : used->top;
    used->bottom = y + 1 > used->bottom ? y + 1 : used->bottom;
}

/* Let only as much be filled as the mask allows. */
static void apply_mask(const struct svg_mask *mask, int y, int *left, int *right)
{
    if (!mask)
        return;
    const struct svg_area *area = &mask->area;
    *left = *left < area->left ? area->left : *left;
    *right = *right > area->right ? area->right : *right;
    if (y < area->top || y >= area->bottom)
        *right = *left;
    const uint8_t *opacity = mask->opacity + (size_t)y * (size_t)svg_canvas.width;
    for (int x = *left; x < *right; x++)
        filled[x] = (uint8_t)((filled[x] * opacity[x] + 127) / 255);
}

static uint32_t blend(uint32_t above, uint32_t below)
{
    return above + multiply(below, 255 - (above >> 24));
}

static uint32_t to_opacity(float opacity)
{
    return !(opacity > 0) ? 0 : opacity >= 1 ? 255 : (uint32_t)(opacity * 255 + 0.5f);
}

void svg_fill(bool is_even_odd, const struct svg_source *source)
{
    struct svg_layer *layer = svg_canvas.layer;
    uint32_t opacity = to_opacity(source->opacity), colour = source->colour;
    bool is_plain = source->kind == SVG_COLOUR;
    if (is_plain)
        colour = multiply(picture_colour(colour >> 16 & 0xFF, colour >> 8 & 0xFF, colour & 0xFF,
                                         colour >> 24), opacity);
    for (int y = first_row; y <= last_row && opacity > 0; y++) {
        int left, right;
        fill_row(y, is_even_odd, &left, &right);
        apply_mask(svg_canvas.mask, y, &left, &right);
        if (left >= right)
            continue;
        if (!is_plain)
            find_colours(source, y, left, right);
        uint32_t *row = layer->pixels + (size_t)y * (size_t)svg_canvas.width;
        for (int x = left; x < right; x++) {
            if (!filled[x])
                continue;
            uint32_t above = is_plain ? colour : multiply(colours[x], opacity);
            row[x] = blend(multiply(above, filled[x]), row[x]);
        }
        use_area(&layer->used, left, right, y);
    }
    forget_lines();
}

/* --- Masks and layers -------------------------------------------------------------------- */

static struct svg_mask *new_mask(void)
{
    struct svg_mask *mask = svg_get(sizeof(*mask));
    mask->opacity = svg_grow(NULL, 0, (size_t)svg_canvas.width * (size_t)svg_canvas.height);
    return mask;
}

struct svg_mask *svg_fill_mask(bool is_even_odd)
{
    struct svg_mask *mask = new_mask();
    for (int y = first_row; y <= last_row; y++) {
        int left, right;
        fill_row(y, is_even_odd, &left, &right);
        apply_mask(svg_canvas.mask, y, &left, &right);
        if (left >= right)
            continue;
        memcpy(mask->opacity + (size_t)y * (size_t)svg_canvas.width + left, filled + left,
               (size_t)(right - left));
        use_area(&mask->area, left, right, y);
    }
    forget_lines();
    return mask;
}

void svg_join_masks(struct svg_mask *mask, struct svg_mask *other)
{
    const struct svg_area *area = &other->area;
    for (int y = area->top; y < area->bottom && area->left < area->right; y++) {
        uint8_t *to = mask->opacity + (size_t)y * (size_t)svg_canvas.width;
        const uint8_t *from = other->opacity + (size_t)y * (size_t)svg_canvas.width;
        for (int x = area->left; x < area->right; x++)
            to[x] = to[x] > from[x] ? to[x] : from[x];
        use_area(&mask->area, area->left, area->right, y);
    }
    svg_mask_free(other);
}

void svg_mask_free(struct svg_mask *mask)
{
    svg_free(mask->opacity);
    mask->opacity = NULL;
}

struct svg_layer *svg_layer_new(void)
{
    struct svg_layer *layer = svg_get(sizeof(*layer));
    layer->pixels = svg_grow(NULL, 0, (size_t)svg_canvas.width * (size_t)svg_canvas.height *
                                          sizeof(uint32_t));
    return layer;
}

void svg_layer_free(struct svg_layer *layer)
{
    svg_free(layer->pixels);
    layer->pixels = NULL;
}

int svg_blend_mode(struct svg_text name)
{
    static const char *const names[] = {
        "normal", "multiply", "screen", "darken", "lighten", "overlay", "hard-light", "difference",
        "exclusion", "color-dodge", "color-burn", "soft-light",
    };
    for (int i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++) {
        if (svg_text_is(name, names[i]))
            return i;
    }
    return 0;
}

float svg_blend(int mode, float above, float below)
{
    switch (mode) {
    case 1:
        return above * below;
    case 2:
        return above + below - above * below;
    case 3:
        return above < below ? above : below;
    case 4:
        return above > below ? above : below;
    case 5: /* the same as the next one, the other way round */
        return svg_blend(6, below, above);
    case 6:
        return above <= 0.5f ? 2 * above * below : svg_blend(2, 2 * above - 1, below);
    case 7:
        return fabsf(above - below);
    case 8:
        return above + below - 2 * above * below;
    case 9:
        return below <= 0 ? 0 : above >= 1 ? 1 : fminf(below / (1 - above), 1);
    case 10:
        return below >= 1 ? 1 : above <= 0 ? 0 : 1 - fminf((1 - below) / above, 1);
    case 11: {
        float curve = below <= 0.25f ? ((16 * below - 12) * below + 4) * below : sqrtf(below);
        return above <= 0.5f ? below - (1 - 2 * above) * below * (1 - below)
                             : below + (2 * above - 1) * (curve - below);
    }
    default:
        return above;
    }
}

/* Put a colour on another one in a way that depends on both. */
static uint32_t mix(int mode, uint32_t above, uint32_t below)
{
    float one = (float)(above >> 24), two = (float)(below >> 24);
    if (one == 0 || two == 0)
        return above + below;
    uint32_t result = (uint32_t)(one + two - one * two / 255 + 0.5f) << 24;
    for (int shift = 0; shift < 24; shift += 8) {
        float a = (float)(above >> shift & 0xFF), b = (float)(below >> shift & 0xFF);
        float both = one * two / 255 * svg_blend(mode, fminf(a / one, 1), fminf(b / two, 1));
        float value = a * (1 - two / 255) + b * (1 - one / 255) + both + 0.5f;
        result |= (uint32_t)fminf(value, (float)(result >> 24)) << shift;
    }
    return result;
}

void svg_layer_draw(const struct svg_layer *layer, float opacity, int mode)
{
    uint32_t whole = to_opacity(opacity);
    const struct svg_mask *mask = svg_canvas.mask;
    for (int y = layer->used.top; y < layer->used.bottom; y++) {
        int left = layer->used.left, right = layer->used.right;
        memset(filled + left, 255, (size_t)(right - left));
        apply_mask(mask, y, &left, &right);
        if (left >= right)
            continue;
        size_t start = (size_t)y * (size_t)svg_canvas.width;
        const uint32_t *from = layer->pixels + start;
        uint32_t *to = svg_canvas.layer->pixels + start;
        for (int x = left; x < right; x++) {
            if (!from[x])
                continue;
            uint32_t above = multiply(multiply(from[x], whole), filled[x]);
            to[x] = mode ? mix(mode, above, to[x]) : blend(above, to[x]);
        }
        use_area(&svg_canvas.layer->used, left, right, y);
    }
}

struct svg_mask *svg_mask_from(const struct svg_layer *layer, bool only_opacity)
{
    struct svg_mask *mask = new_mask();
    for (int y = layer->used.top; y < layer->used.bottom; y++) {
        int left = layer->used.left, right = layer->used.right;
        const uint32_t *from = layer->pixels + (size_t)y * (size_t)svg_canvas.width;
        for (int x = left; x < right; x++) {
            uint32_t colour = from[x]; /* the parts are multiplied by the opacity already */
            uint32_t light = (colour >> 16 & 0xFF) * 54 + (colour >> 8 & 0xFF) * 183 +
                             (colour & 0xFF) * 19;
            filled[x] = (uint8_t)(only_opacity ? colour >> 24 : (light + 128) >> 8);
        }
        apply_mask(svg_canvas.mask, y, &left, &right);
        if (left >= right)
            continue;
        memcpy(mask->opacity + (size_t)y * (size_t)svg_canvas.width + left, filled + left,
               (size_t)(right - left));
        use_area(&mask->area, left, right, y);
    }
    return mask;
}
