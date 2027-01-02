#include <math.h>

#include "browser.h"

/* Round corners, shadows and gradients: what needs more than areas in one colour. */

/* The function of the library uses the x87, which is slow for one pixel after another. */
static float root(float x)
{
    return __builtin_sqrtf(x);
}

static float larger(float a, float b)
{
    return a > b ? a : b;
}

static float smaller(float a, float b)
{
    return a < b ? a : b;
}

static float between(float x, float least, float most)
{
    return smaller(larger(x, least), most);
}

static int round_up(float x)
{
    int whole = (int)x;
    return (float)whole < x ? whole + 1 : whole;
}

static float pixels_of(struct size size)
{
    return (float)size.pixels / SIZE_UNIT;
}

/* Put a colour on another one, where `part` of 256 is of the first one. */
static uint32_t mix(uint32_t below, uint32_t above, int part)
{
    uint32_t a = (uint32_t)part, b = 256 - a;
    return (((below & 0xFF00FF) * b + (above & 0xFF00FF) * a) >> 8 & 0xFF00FF) |
           (((below & 0x00FF00) * b + (above & 0x00FF00) * a) >> 8 & 0x00FF00);
}

static int to_part(float opacity)
{
    return (int)(between(opacity, 0, 1) * 256 + 0.5f);
}

/* --- Round corners ------------------------------------------------------------- */

bool radii_find(const struct style *style, struct area area, struct radii *radii)
{
    bool is_round = false;
    for (int i = 0; i < CORNERS; i++) {
        radii->x[i] = larger(pixels_of(style->radius[i]) + (float)style->radius[i].percent *
                                 (float)area.width / (100 * SIZE_UNIT), 0);
        radii->y[i] = larger(pixels_of(style->radius[i]) + (float)style->radius[i].percent *
                                 (float)area.height / (100 * SIZE_UNIT), 0);
        if (radii->x[i] < 0.5f || radii->y[i] < 0.5f)
            radii->x[i] = radii->y[i] = 0;
        is_round |= radii->x[i] > 0;
    }
    if (!is_round || area.width <= 0 || area.height <= 0)
        return false;
    /* If two are longer than the side between them, all get smaller. */
    float top = radii->x[CORNER_TOP_LEFT] + radii->x[CORNER_TOP_RIGHT];
    float bottom = radii->x[CORNER_BOTTOM_LEFT] + radii->x[CORNER_BOTTOM_RIGHT];
    float left = radii->y[CORNER_TOP_LEFT] + radii->y[CORNER_BOTTOM_LEFT];
    float right = radii->y[CORNER_TOP_RIGHT] + radii->y[CORNER_BOTTOM_RIGHT];
    float width = (float)area.width / larger(larger(top, bottom), 1);
    float height = (float)area.height / larger(larger(left, right), 1);
    float factor = smaller(width, height);
    for (int i = 0; i < CORNERS && factor < 1; i++) {
        radii->x[i] *= factor;
        radii->y[i] *= factor;
    }
    return true;
}

static bool is_right(int corner)
{
    return corner == CORNER_TOP_RIGHT || corner == CORNER_BOTTOM_RIGHT;
}

static bool is_bottom(int corner)
{
    return corner == CORNER_BOTTOM_RIGHT || corner == CORNER_BOTTOM_LEFT;
}

struct radii radii_inside(const struct radii *radii, const int borders[SIDES])
{
    struct radii inside;
    for (int i = 0; i < CORNERS; i++) {
        inside.x[i] = radii->x[i] - (float)borders[is_right(i) ? SIDE_RIGHT : SIDE_LEFT];
        inside.y[i] = radii->y[i] - (float)borders[is_bottom(i) ? SIDE_BOTTOM : SIDE_TOP];
        if (inside.x[i] <= 0 || inside.y[i] <= 0)
            inside.x[i] = inside.y[i] = 0;
    }
    return inside;
}

/* How much of a pixel is within a round corner. `x` and `y` are its distance from the centre of the
 * curve, towards the corner. */
static float corner_part(float x, float y, float radius_x, float radius_y)
{
    if (x <= 0 || y <= 0 || radius_x <= 0 || radius_y <= 0)
        return 1;
    if (radius_x == radius_y)
        return between(radius_x - root(x * x + y * y) + 0.5f, 0, 1);
    float across = x / radius_x, down = y / radius_y;
    float distance = root(across * across + down * down);
    float slope_x = across / radius_x, slope_y = down / radius_y;
    float slope = root(slope_x * slope_x + slope_y * slope_y) / distance;
    return between((1 - distance) / slope + 0.5f, 0, 1);
}

/* How much of a pixel is within an area with round corners. */
static float part_inside(struct area area, const struct radii *radii, int x, int y)
{
    if (!area_contains(area, x, y))
        return 0;
    float left = (float)(x - area.x) + 0.5f, top = (float)(y - area.y) + 0.5f;
    float right = (float)area.width - left, bottom = (float)area.height - top, part = 1;
    for (int i = 0; i < CORNERS; i++)
        part *= corner_part(radii->x[i] - (is_right(i) ? right : left),
                            radii->y[i] - (is_bottom(i) ? bottom : top), radii->x[i],
                            radii->y[i]);
    return part;
}

/* The part of an area around a corner that is so large. */
static struct area corner_area(struct area area, int corner, int width, int height)
{
    width = width < area.width ? width : area.width;
    height = height < area.height ? height : area.height;
    return (struct area){ is_right(corner) ? area.x + area.width - width : area.x,
                          is_bottom(corner) ? area.y + area.height - height : area.y, width,
                          height };
}

void rounding_start(struct rounding *rounding, struct area area, const struct radii *radii)
{
    size_t size = 0;
    rounding->area = area;
    rounding->radii = *radii;
    rounding->before = NULL;
    for (int i = 0; i < CORNERS; i++) {
        struct area corner = corner_area(area, i, round_up(radii->x[i]), round_up(radii->y[i]));
        corner = area_intersect(drawn_area(), corner);
        rounding->corners[i] = corner;
        size += (size_t)corner.width * (size_t)corner.height;
    }
    uint32_t *next = size > 0 ? malloc(size * sizeof(*next)) : NULL;
    rounding->before = next; /* without the memory, the corners are not round */
    for (int i = 0; i < CORNERS && next; i++) {
        struct area corner = rounding->corners[i];
        for (int y = corner.y; y < corner.y + corner.height; y++, next += corner.width) {
            memcpy(next, row_start(corner.x, y, corner.width),
                   (size_t)corner.width * sizeof(*next));
            row_end();
        }
    }
}

void rounding_end(struct rounding *rounding)
{
    const uint32_t *next = rounding->before;
    for (int i = 0; i < CORNERS && next; i++) {
        struct area corner = rounding->corners[i];
        for (int y = corner.y; y < corner.y + corner.height; y++, next += corner.width) {
            uint32_t *pixels = row_start(corner.x, y, corner.width);
            for (int x = 0; x < corner.width; x++) {
                int part = to_part(part_inside(rounding->area, &rounding->radii, corner.x + x, y));
                if (part < 256)
                    pixels[x] = mix(next[x], pixels[x], part);
            }
            row_end();
        }
    }
    free(rounding->before);
    rounding->before = NULL;
}

void draw_round_borders(struct area area, const struct radii *radii, const int widths[SIDES],
                        const uint32_t colours[SIDES])
{
    struct radii inner = radii_inside(radii, widths);
    struct area inside = { area.x + widths[SIDE_LEFT], area.y + widths[SIDE_TOP],
                           area.width - widths[SIDE_LEFT] - widths[SIDE_RIGHT],
                           area.height - widths[SIDE_TOP] - widths[SIDE_BOTTOM] };
    int across[CORNERS], down[CORNERS];
    for (int i = 0; i < CORNERS; i++) {
        int side_x = is_right(i) ? SIDE_RIGHT : SIDE_LEFT;
        int side_y = is_bottom(i) ? SIDE_BOTTOM : SIDE_TOP;
        across[i] = (int)larger((float)round_up(radii->x[i]), (float)widths[side_x]);
        down[i] = (int)larger((float)round_up(radii->y[i]), (float)widths[side_y]);
        across[i] = across[i] > (area.width + 1) / 2 ? (area.width + 1) / 2 : across[i];
        down[i] = down[i] > (area.height + 1) / 2 ? (area.height + 1) / 2 : down[i];
        struct area corner = area_intersect(drawn_area(),
                                            corner_area(area, i, across[i], down[i]));
        for (int y = corner.y; y < corner.y + corner.height; y++) {
            uint32_t *pixels = row_start(corner.x, y, corner.width);
            for (int x = corner.x; x < corner.x + corner.width; x++) {
                /* This is nothing where the border has no width. */
                int part = to_part(part_inside(area, radii, x, y) -
                                   part_inside(inside, &inner, x, y));
                /* The two sides meet on a line from the outer corner to the inner one. */
                int from_x = is_right(i) ? area.x + area.width - 1 - x : x - area.x;
                int from_y = is_bottom(i) ? area.y + area.height - 1 - y : y - area.y;
                bool is_vertical = from_x * widths[side_y] < from_y * widths[side_x];
                uint32_t colour = colours[is_vertical ? side_x : side_y];
                if (part > 0 && colour >> 24 > 0)
                    pixels[x - corner.x] = mix(pixels[x - corner.x], colour, part);
            }
            row_end();
        }
    }
    const struct area straight[SIDES] = {
        [SIDE_TOP] = { area.x + across[CORNER_TOP_LEFT], area.y,
                       area.width - across[CORNER_TOP_LEFT] - across[CORNER_TOP_RIGHT],
                       widths[SIDE_TOP] },
        [SIDE_RIGHT] = { area.x + area.width - widths[SIDE_RIGHT],
                         area.y + down[CORNER_TOP_RIGHT], widths[SIDE_RIGHT],
                         area.height - down[CORNER_TOP_RIGHT] - down[CORNER_BOTTOM_RIGHT] },
        [SIDE_BOTTOM] = { area.x + across[CORNER_BOTTOM_LEFT],
                          area.y + area.height - widths[SIDE_BOTTOM],
                          area.width - across[CORNER_BOTTOM_LEFT] - across[CORNER_BOTTOM_RIGHT],
                          widths[SIDE_BOTTOM] },
        [SIDE_LEFT] = { area.x, area.y + down[CORNER_TOP_LEFT], widths[SIDE_LEFT],
                        area.height - down[CORNER_TOP_LEFT] - down[CORNER_BOTTOM_LEFT] },
    };
    for (int side = 0; side < SIDES; side++) {
        struct area part = straight[side];
        if (colours[side] >> 24 > 0 && part.width > 0 && part.height > 0)
            fill(part.x, part.y, part.width, part.height, colours[side] & 0xFFFFFF);
    }
}

/* --- Layers ---------------------------------------------------------------------- */

struct text next_layer(struct text *rest)
{
    struct scanner scanner = { rest->start, rest->start + rest->length, NULL };
    struct text layer = { rest->start, rest->length };
    for (;;) {
        struct token token = css_next(&scanner);
        bool is_comma = token.type == TOKEN_OTHER && token.c == ',';
        if (is_comma || token.type == TOKEN_END) {
            layer.length = (size_t)(token.start - layer.start);
            rest->start = scanner.at;
            rest->length = (size_t)(scanner.end - scanner.at);
            return text_trim(layer);
        }
        if (token.type == TOKEN_FUNCTION)
            css_skip_block(&scanner);
    }
}

/* --- Shadows --------------------------------------------------------------------- */

#define MAX_SHADOWS 8
#define MAX_BLUR    200

struct shadow {
    float x, y, blur, spread;
    uint32_t colour;
    bool is_inside;
};

/* Read one such as "inset 0 1px 2px rgb(0 0 0 / 20%)". Returns false if it is not valid. */
static bool read_shadow(const struct style *style, struct text text, struct shadow *shadow)
{
    struct context context = layout_context(style);
    struct scanner scanner = { text.start, text.start + text.length, NULL };
    struct value value;
    float lengths[4] = { 0 };
    int count = 0;
    *shadow = (struct shadow){ .colour = style->colour };
    while (value_next(&scanner, &value)) {
        if (value.kind == VALUE_COLOUR) {
            if (value.colour != COLOUR_CURRENT)
                shadow->colour = value.colour;
        } else if (value.kind == VALUE_TEXT) {
            if (!text_is(value.text, "inset"))
                return false;
            shadow->is_inside = true;
        } else if (count < 4) {
            bool is_zero = value.kind == VALUE_NUMBER && value.number == 0;
            struct size size = is_zero ? (struct size){ 0 } : value_size(&value, &context);
            if (size.kind != SIZE_LENGTH)
                return false;
            lengths[count++] = between(pixels_of(size), -10000, 10000);
        }
    }
    shadow->x = lengths[0];
    shadow->y = lengths[1];
    shadow->blur = between(lengths[2], 0, MAX_BLUR);
    shadow->spread = lengths[3];
    return count >= 2;
}

static int read_shadows(const struct style *style, struct shadow shadows[MAX_SHADOWS])
{
    struct text rest = *style->shadow;
    int count = 0;
    while (rest.length > 0 && count < MAX_SHADOWS) {
        if (!read_shadow(style, next_layer(&rest), &shadows[count++]))
            return 0;
    }
    return count;
}

/* How far a shadow can be seen outside of its shape. */
static float soft_edge(const struct shadow *shadow)
{
    return shadow->blur * 1.5f;
}

int shadow_reach(const struct style *style)
{
    struct shadow shadows[MAX_SHADOWS];
    float reach = 0;
    for (int i = read_shadows(style, shadows); i-- > 0;) {
        const struct shadow *shadow = &shadows[i];
        if (!shadow->is_inside)
            reach = larger(reach, soft_edge(shadow) + shadow->spread +
                                      larger(fabsf(shadow->x), fabsf(shadow->y)));
    }
    return round_up(smaller(reach, 1000));
}

/* The part of a normal distribution that is below x, where its deviation is 1. */
static float below_normal(float x)
{
    float z = fabsf(x) * 0.70710678f;
    float sum = 1 + z * (0.278393f + z * (0.230389f + z * (0.000972f + z * 0.078108f)));
    float above = 0.5f / (sum * sum * sum * sum);
    return x < 0 ? above : 1 - above;
}

/* An area with round corners and a soft edge. */
struct shape {
    float left, top, right, bottom;
    struct radii radii;
    float deviation; /* or 0 for a hard edge */
    bool is_angular; /* the corners are not rounder than the soft edge makes them */
};

static float soft_part(float at, float from, float to, float deviation)
{
    return below_normal((at - from) / deviation) - below_normal((at - to) / deviation);
}

static float shape_part(const struct shape *shape, float x, float y, float part_x, float part_y)
{
    if (shape->is_angular)
        return part_x * part_y;
    /* How far it is from the edge, which is negative outside. */
    float middle_x = (shape->left + shape->right) / 2, middle_y = (shape->top + shape->bottom) / 2;
    int corner = y < middle_y ? (x < middle_x ? CORNER_TOP_LEFT : CORNER_TOP_RIGHT)
                              : (x < middle_x ? CORNER_BOTTOM_LEFT : CORNER_BOTTOM_RIGHT);
    float radius = smaller(shape->radii.x[corner], shape->radii.y[corner]);
    float across = fabsf(x - middle_x) - (shape->right - shape->left) / 2 + radius;
    float down = fabsf(y - middle_y) - (shape->bottom - shape->top) / 2 + radius;
    float distance = across > 0 && down > 0 ? radius - root(across * across + down * down)
                                            : radius - larger(across, down);
    return shape->deviation > 0 ? below_normal(distance / shape->deviation)
                                : between(distance + 0.5f, 0, 1);
}

static void draw_shadow(const struct shadow *shadow, struct area area, const struct radii *radii)
{
    static float columns[8192];
    const struct radii none = { { 0 }, { 0 } };
    bool is_inside = shadow->is_inside;
    float spread = is_inside ? -shadow->spread : shadow->spread, edge = soft_edge(shadow);
    struct shape shape = {
        .left = (float)area.x + shadow->x - spread, .top = (float)area.y + shadow->y - spread,
        .right = (float)(area.x + area.width) + shadow->x + spread,
        .bottom = (float)(area.y + area.height) + shadow->y + spread,
        .radii = radii ? *radii : none, .deviation = shadow->blur / 2, .is_angular = true,
    };
    bool is_empty = shape.right <= shape.left || shape.bottom <= shape.top;
    if (shadow->colour >> 24 == 0 || (is_empty && !is_inside))
        return;
    for (int i = 0; i < CORNERS; i++) {
        if (shape.radii.x[i] > 0) {
            shape.radii.x[i] = larger(shape.radii.x[i] + spread, 0);
            shape.radii.y[i] = larger(shape.radii.y[i] + spread, 0);
        }
        shape.is_angular &= shape.radii.x[i] <= shadow->blur && shape.radii.y[i] <= shadow->blur;
    }
    shape.is_angular &= shape.deviation > 0;

    struct area drawn = area;
    if (!is_inside) {
        int left = (int)floorf(shape.left - edge), top = (int)floorf(shape.top - edge);
        drawn = (struct area){ left, top, round_up(shape.right + edge) - left,
                               round_up(shape.bottom + edge) - top };
    }
    drawn = area_intersect(drawn_area(), drawn);
    if (drawn.width > (int)(sizeof(columns) / sizeof(columns[0])))
        return;
    for (int i = 0; i < drawn.width && shape.is_angular; i++)
        columns[i] = soft_part((float)(drawn.x + i) + 0.5f, shape.left, shape.right,
                               shape.deviation);

    /* The middle of the box covers its shadow, so nothing has to be drawn there. */
    float widest = 0, highest = 0;
    for (int i = 0; i < CORNERS && radii; i++) {
        widest = larger(widest, radii->x[i]);
        highest = larger(highest, radii->y[i]);
    }
    int edge_y = round_up(highest), edge_x = round_up(widest);
    float opacity = (float)(shadow->colour >> 24) / 255;
    for (int y = drawn.y; y < drawn.y + drawn.height; y++) {
        uint32_t *pixels = row_start(drawn.x, y, drawn.width);
        float middle_y = (float)y + 0.5f;
        float row = shape.is_angular ? soft_part(middle_y, shape.top, shape.bottom,
                                                 shape.deviation) : 0;
        bool is_in_box = y >= area.y && y < area.y + area.height;
        bool has_corner = is_in_box && radii &&
                          (y < area.y + edge_y || y >= area.y + area.height - edge_y);
        int covered = area.x + (has_corner ? edge_x : 0);
        int covered_end = area.x + area.width - (has_corner ? edge_x : 0);
        for (int i = 0; i < drawn.width; i++) {
            int x = drawn.x + i;
            if (!is_inside && is_in_box && x >= covered && x < covered_end) {
                i += covered_end - x - 1;
                continue;
            }
            float part = is_empty ? 0 : shape_part(&shape, (float)x + 0.5f, middle_y,
                                                   shape.is_angular ? columns[i] : 0, row);
            if (is_inside)
                part = 1 - part;
            if (part < 0.002f)
                continue;
            if (has_corner) {
                float inside = part_inside(area, radii, x, y);
                part *= is_inside ? inside : 1 - inside;
            }
            pixels[i] = mix(pixels[i], shadow->colour, to_part(part * opacity));
        }
        row_end();
    }
}

void draw_shadows(const struct style *style, struct area area, const struct radii *radii,
                  bool is_inside)
{
    struct shadow shadows[MAX_SHADOWS];
    if (!style->shadow || area.width <= 0 || area.height <= 0)
        return;
    for (int i = read_shadows(style, shadows); i-- > 0;) { /* the first one is on top */
        if (shadows[i].is_inside == is_inside)
            draw_shadow(&shadows[i], area, radii);
    }
}

/* --- Gradients ------------------------------------------------------------------- */

#define MAX_STOPS 32
#define STEPS     1024 /* so many colours are found out before */

enum kind { LINEAR, RADIAL, CONIC };
enum extent { FARTHEST_CORNER, FARTHEST_SIDE, CLOSEST_CORNER, CLOSEST_SIDE };
enum interpolation { INTERPOLATE_DEFAULT, INTERPOLATE_SRGB, INTERPOLATE_OKLAB };

struct stop {
    float colour[4]; /* premultiplied components in the interpolation space, and alpha */
    uint32_t srgb;
    struct oklab lab;
    float at;        /* from 0 to 1 */
    bool has_place;
    bool is_oklab;
    bool is_hint; /* there is no colour, but the middle between the others is here */
};

struct gradient {
    enum kind kind;
    enum interpolation interpolation;
    bool has_oklab;
    bool repeats;
    struct context context;
    struct stop stops[MAX_STOPS];
    int count;
    float length; /* in pixels, for the places of the colours */

    /* Where a pixel is in it is a sum for a linear one, and a distance or an angle from the centre
     * for the others. */
    float centre_x, centre_y;
    float step_x, step_y;
    float angle;

    uint32_t colours[STEPS]; /* like those of pictures */
    bool is_opaque;
};

/* The settings before the colours. */
struct settings {
    float angle; /* clockwise from the top, in radians */
    int to_x, to_y; /* or else the side or corner where it ends: -1, 0 or 1 */
    bool is_circle;
    enum extent extent;
    struct size sizes[2];
    int size_count;
    struct size x, y;
    enum interpolation interpolation;
};

static bool read_angle(const struct token *token, float *angle)
{
    float number = (float)token->number / FIXED_ONE, pi = (float)M_PI;
    if (token->type == TOKEN_NUMBER && token->number == 0)
        *angle = 0;
    else if (token->type != TOKEN_DIMENSION)
        return false;
    else if (text_is(token->text, "deg"))
        *angle = number * pi / 180;
    else if (text_is(token->text, "turn"))
        *angle = number * 2 * pi;
    else if (text_is(token->text, "rad"))
        *angle = number;
    else if (text_is(token->text, "grad"))
        *angle = number * pi / 200;
    else
        return false;
    return true;
}

bool gradient_find(struct text layer, struct text *gradient)
{
    struct scanner scanner = { layer.start, layer.start + layer.length, NULL };
    for (;;) {
        struct token token = css_next(&scanner);
        if (token.type == TOKEN_END)
            return false;
        if (token.type != TOKEN_FUNCTION)
            continue;
        css_skip_block(&scanner);
        if (text_contains(token.text, "-gradient") && !text_is(token.text, "-webkit-gradient")) {
            *gradient = (struct text){ token.start, (size_t)(scanner.at - token.start) };
            return true;
        }
    }
}

/* Read what can come before the colours. Returns false if it is a colour already. */
static bool read_settings(struct gradient *gradient, struct text text, bool is_old,
                          struct settings *settings)
{
    struct scanner scanner = { text.start, text.start + text.length, NULL };
    bool has_any = false, is_to = is_old;
    for (;;) {
        struct scanner before = scanner;
        struct token token = css_next(&scanner);
        struct value value;
        if (token.type == TOKEN_SPACE)
            continue;
        if (token.type == TOKEN_END)
            return has_any;
        if (gradient->kind != RADIAL && read_angle(&token, &settings->angle)) {
            settings->to_x = settings->to_y = 0;
            if (is_old) /* it was counted from the right side, and to the left */
                settings->angle = (float)M_PI_2 - settings->angle;
        } else if (token.type == TOKEN_NAME && text_is(token.text, "at")) {
            value_position(&settings->x, &settings->y,
                           (struct text){ scanner.at, (size_t)(scanner.end - scanner.at) },
                           &gradient->context);
            return true;
        } else if (token.type == TOKEN_NAME && text_is(token.text, "in")) {
            do {
                token = css_next(&scanner);
            } while (token.type == TOKEN_SPACE);
            if (token.type == TOKEN_NAME && text_is(token.text, "oklab"))
                settings->interpolation = INTERPOLATE_OKLAB;
            else if (token.type == TOKEN_NAME && text_is(token.text, "srgb"))
                settings->interpolation = INTERPOLATE_SRGB;
            else
                return true; /* retain the existing fallback for other interpolation spaces */
        } else if (token.type == TOKEN_NAME && text_is(token.text, "to")) {
            settings->to_x = settings->to_y = 0;
            is_to = true;
        } else if (token.type == TOKEN_NAME && is_to && gradient->kind == LINEAR &&
                   (text_is(token.text, "left") || text_is(token.text, "right") ||
                    text_is(token.text, "top") || text_is(token.text, "bottom"))) {
            int sign = is_old ? -1 : 1; /* it was where it starts */
            if (is_old && !has_any)
                settings->to_x = settings->to_y = 0;
            if (text_is(token.text, "left") || text_is(token.text, "right"))
                settings->to_x = text_is(token.text, "left") ? -sign : sign;
            else
                settings->to_y = text_is(token.text, "top") ? -sign : sign;
        } else if (token.type == TOKEN_NAME && text_is(token.text, "circle")) {
            settings->is_circle = true;
        } else if (token.type == TOKEN_NAME && text_is(token.text, "closest-side")) {
            settings->extent = CLOSEST_SIDE;
        } else if (token.type == TOKEN_NAME && text_is(token.text, "closest-corner")) {
            settings->extent = CLOSEST_CORNER;
        } else if (token.type == TOKEN_NAME && text_is(token.text, "farthest-side")) {
            settings->extent = FARTHEST_SIDE;
        } else if (token.type == TOKEN_NAME &&
                   (text_is(token.text, "ellipse") || text_is(token.text, "farthest-corner") ||
                    text_is(token.text, "from"))) {
            /* this is how it is anyway */
        } else {
            scanner = before;
            if (gradient->kind != RADIAL || !value_next(&scanner, &value) ||
                (value.kind != VALUE_LENGTH && value.kind != VALUE_MATH) ||
                settings->size_count == 2)
                return false;
            settings->sizes[settings->size_count++] = value_size(&value, &gradient->context);
        }
        has_any = true;
    }
}

/* Read a colour and its places, of which there can be two. Returns false if it is not valid. */
static bool read_stop(struct gradient *gradient, struct text text, uint32_t current)
{
    struct scanner scanner = { text.start, text.start + text.length, NULL };
    struct stop stop = { .is_hint = true };
    float places[2];
    int place_count = 0;
    for (;;) {
        struct scanner before = scanner;
        struct token token = css_next(&scanner);
        struct value value;
        float angle, place;
        if (token.type == TOKEN_SPACE)
            continue;
        if (token.type == TOKEN_END)
            break;
        if (gradient->kind == CONIC && read_angle(&token, &angle)) {
            place = angle / (2 * (float)M_PI);
        } else {
            scanner = before;
            if (!value_next(&scanner, &value))
                return false;
            if (value.kind == VALUE_COLOUR) {
                stop.srgb = value.colour == COLOUR_CURRENT ? current : value.colour;
                stop.is_oklab = value.is_oklab;
                if (stop.is_oklab)
                    stop.lab = value.lab;
                gradient->has_oklab |= stop.is_oklab;
                stop.is_hint = false;
                continue;
            }
            struct size size = value.kind == VALUE_NUMBER && value.number == 0
                                   ? (struct size){ 0 } : value_size(&value, &gradient->context);
            if (size.kind != SIZE_LENGTH)
                return false;
            place = pixels_of(size) / gradient->length +
                    (float)size.percent / (100 * SIZE_UNIT);
        }
        if (place_count == 2)
            return false;
        places[place_count++] = place;
    }
    if (stop.is_hint && place_count != 1)
        return false;
    for (int i = 0; i == 0 || i < place_count; i++) { /* two are for the same colour between them */
        if (gradient->count == MAX_STOPS)
            return true;
        stop.has_place = place_count > 0;
        stop.at = stop.has_place ? places[i] : 0;
        gradient->stops[gradient->count++] = stop;
    }
    return true;
}

static struct stop blend_stops(const struct stop *a, const struct stop *b, float part)
{
    struct stop result = { .at = a->at + (b->at - a->at) * part };
    for (int i = 0; i < 4; i++)
        result.colour[i] = a->colour[i] + (b->colour[i] - a->colour[i]) * part;
    return result;
}

/* Find out the places that are not given, and the colour where the page only says where the middle
 * is. Returns false if there are not enough colours. */
static bool complete_stops(struct gradient *gradient)
{
    struct stop *stops = gradient->stops;
    int count = gradient->count;
    if (count < 2 || stops[0].is_hint || stops[count - 1].is_hint)
        return false;
    for (int i = 0; i < count; i++) {
        struct stop *stop = &stops[i];
        if (stop->is_hint)
            continue;
        float alpha = (float)(stop->srgb >> 24) / 255;
        stop->colour[3] = alpha;
        if (gradient->interpolation == INTERPOLATE_OKLAB) {
            struct oklab lab = stop->is_oklab ? stop->lab : srgb_to_oklab(stop->srgb);
            stop->colour[0] = lab.lightness * alpha;
            stop->colour[1] = lab.a * alpha;
            stop->colour[2] = lab.b * alpha;
        } else {
            for (int c = 0; c < 3; c++)
                stop->colour[c] = (float)(stop->srgb >> (16 - 8 * c) & 255) * alpha;
        }
    }
    if (!stops[0].has_place)
        stops[0].at = 0, stops[0].has_place = true;
    if (!stops[count - 1].has_place)
        stops[count - 1].at = 1, stops[count - 1].has_place = true;
    float last = stops[0].at;
    for (int i = 1; i < count; i++) {
        if (stops[i].has_place)
            last = stops[i].at = larger(stops[i].at, last);
    }
    for (int i = 1; i < count; i++) {
        int next = i;
        while (!stops[next].has_place)
            next++;
        float step = (stops[next].at - stops[i - 1].at) / (float)(next - i + 1);
        for (; i < next; i++) {
            stops[i].at = stops[i - 1].at + step;
            stops[i].has_place = true;
        }
    }
    for (int i = 1; i + 1 < count; i++) {
        if (stops[i].is_hint) {
            float at = stops[i].at;
            stops[i] = blend_stops(&stops[i - 1], &stops[i + 1], 0.5f);
            stops[i].at = at;
        }
    }
    return true;
}

static void find_colours(struct gradient *gradient)
{
    const struct stop *stops = gradient->stops;
    int next = 1, last = gradient->count - 1;
    float from = stops[0].at, whole = stops[last].at - from;
    gradient->is_opaque = true;
    for (int i = 0; i < STEPS; i++) {
        float at = from + whole * ((float)i + 0.5f) / STEPS;
        while (next < last && stops[next].at <= at)
            next++;
        float length = stops[next].at - stops[next - 1].at;
        float part = length > 0 ? between((at - stops[next - 1].at) / length, 0, 1) : 1;
        struct stop mixed = blend_stops(&stops[next - 1], &stops[next], part);
        if (i == 0 || i == STEPS - 1) /* these are also for what is before and after all */
            mixed = stops[i == 0 ? 0 : last];
        float alpha = mixed.colour[3];
        if (gradient->interpolation == INTERPOLATE_OKLAB && alpha > 0) {
            struct oklab lab = { mixed.colour[0] / alpha, mixed.colour[1] / alpha,
                                 mixed.colour[2] / alpha };
            uint32_t srgb = oklab_to_srgb(lab, alpha);
            for (int c = 0; c < 3; c++)
                mixed.colour[c] = (float)(srgb >> (16 - 8 * c) & 255) * alpha;
        }
        uint32_t colour = (uint32_t)(alpha * 255 + 0.5f);
        for (int c = 0; c < 3; c++)
            colour = colour << 8 | (uint32_t)(mixed.colour[c] + 0.5f);
        gradient->colours[i] = colour;
        gradient->is_opaque &= colour >> 24 == 0xFF;
    }
}

/* Find out where it goes in an area of this size. */
static void place_gradient(struct gradient *gradient, const struct settings *settings, float width,
                           float height)
{
    if (gradient->kind == LINEAR) {
        float across = (float)settings->to_x, down = (float)settings->to_y;
        if (across == 0 && down == 0) {
            across = sinf(settings->angle);
            down = -cosf(settings->angle);
        } else if (across != 0 && down != 0) { /* so the other corners have the colour of the middle */
            float diagonal = larger(root(width * width + height * height), 0.01f);
            across *= height / diagonal;
            down *= width / diagonal;
        }
        gradient->length = larger(fabsf(across) * width + fabsf(down) * height, 0.01f);
        gradient->centre_x = width / 2;
        gradient->centre_y = height / 2;
        gradient->step_x = across / gradient->length;
        gradient->step_y = down / gradient->length;
        return;
    }
    float x = (float)size_in(settings->x, (int)width), y = (float)size_in(settings->y, (int)height);
    gradient->centre_x = x;
    gradient->centre_y = y;
    gradient->angle = settings->angle;
    gradient->length = 1;
    if (gradient->kind == CONIC)
        return;
    bool is_closest = settings->extent == CLOSEST_SIDE || settings->extent == CLOSEST_CORNER;
    bool is_side = settings->extent == CLOSEST_SIDE || settings->extent == FARTHEST_SIDE;
    float left = fabsf(x), right = fabsf(width - x), top = fabsf(y), bottom = fabsf(height - y);
    float across = is_closest ? smaller(left, right) : larger(left, right);
    float down = is_closest ? smaller(top, bottom) : larger(top, bottom);
    if (settings->size_count > 0) {
        across = (float)size_in(settings->sizes[0], (int)width);
        down = settings->size_count > 1 ? (float)size_in(settings->sizes[1], (int)height) : across;
    } else if (settings->is_circle) {
        across = !is_side ? root(across * across + down * down)
               : is_closest ? smaller(across, down) : larger(across, down);
        down = across;
    } else if (!is_side) {
        across *= 1.41421356f;
        down *= 1.41421356f;
    }
    across = larger(across, 0.01f);
    down = larger(down, 0.01f);
    gradient->length = across;
    gradient->step_x = 1 / across;
    gradient->step_y = 1 / down;
}

static bool read_gradient(const struct style *style, struct text text, struct area tile,
                          struct gradient *gradient)
{
    struct scanner scanner = { text.start, text.start + text.length, NULL };
    struct token name = css_next(&scanner);
    struct text rest = css_skip_block(&scanner);
    bool is_old = name.text.length > 0 && name.text.start[0] == '-';
    *gradient = (struct gradient){ .context = layout_context(style) };
    gradient->kind = text_contains(name.text, "radial") ? RADIAL
                   : text_contains(name.text, "conic") ? CONIC : LINEAR;
    gradient->repeats = text_contains(name.text, "repeating-");
    const struct size middle = { .percent = 50 * SIZE_UNIT };
    struct settings settings = { .to_y = gradient->kind == LINEAR, .x = middle, .y = middle };
    struct settings defaults = settings;
    struct text after = rest, first = next_layer(&after);
    if (read_settings(gradient, first, is_old, &settings))
        rest = after;
    else
        settings = defaults;
    place_gradient(gradient, &settings, (float)tile.width, (float)tile.height);
    while (rest.length > 0) {
        if (!read_stop(gradient, next_layer(&rest), style->colour))
            return false;
    }
    gradient->interpolation = settings.interpolation;
    if (gradient->interpolation == INTERPOLATE_DEFAULT && gradient->has_oklab)
        gradient->interpolation = INTERPOLATE_OKLAB;
    if (!complete_stops(gradient))
        return false;
    find_colours(gradient);
    return true;
}

static void draw_tile(const struct gradient *gradient, struct area tile)
{
    struct area drawn = area_intersect(drawn_area(), tile);
    const struct stop *stops = gradient->stops;
    float from = stops[0].at, whole = stops[gradient->count - 1].at - from;
    float scale = whole > 0 ? 1 / whole : 0;
    for (int row = 0; row < drawn.height; row++) {
        uint32_t *pixels = row_start(drawn.x, drawn.y + row, drawn.width);
        float y = (float)(drawn.y + row - tile.y) + 0.5f - gradient->centre_y;
        for (int i = 0; i < drawn.width; i++) {
            float x = (float)(drawn.x + i - tile.x) + 0.5f - gradient->centre_x, at;
            if (gradient->kind == LINEAR) {
                at = x * gradient->step_x + y * gradient->step_y + 0.5f;
            } else if (gradient->kind == RADIAL) {
                float across = x * gradient->step_x, down = y * gradient->step_y;
                at = root(across * across + down * down);
            } else {
                at = (atan2f(x, -y) - gradient->angle) / (2 * (float)M_PI);
                at -= floorf(at);
            }
            /* Without a length, everything after the place has the last colour. */
            float part = whole > 0 ? (at - from) * scale : at < from ? 0 : 1;
            if (gradient->repeats && whole > 0) {
                part = between(part, -1e6f, 1e6f);
                int periods = (int)part;
                part -= (float)(periods - (part < (float)periods));
            }
            int step = part <= 0 ? 0 : part >= 1 ? STEPS - 1 : (int)(part * STEPS);
            uint32_t colour = gradient->colours[step < STEPS ? step : STEPS - 1];
            if (gradient->is_opaque) {
                pixels[i] = colour & 0xFFFFFF;
                continue;
            }
            uint32_t left = 256 - (colour >> 24) - (colour >> 31);
            pixels[i] = (colour & 0xFFFFFF) + (((pixels[i] & 0xFF00FF) * left >> 8 & 0xFF00FF) |
                                               ((pixels[i] & 0x00FF00) * left >> 8 & 0x00FF00));
        }
        row_end();
    }
}

void draw_gradient(const struct style *style, struct text text, struct area tile,
                   enum repeat repeat)
{
    static struct gradient gradient;
    struct area range = tile_range(tile, repeat);
    if (range.width <= 0 || !read_gradient(style, text, tile, &gradient))
        return;
    for (int y = range.y; y < range.y + range.height; y += tile.height) {
        for (int x = range.x; x < range.x + range.width; x += tile.width)
            draw_tile(&gradient, (struct area){ x, y, tile.width, tile.height });
    }
}
