#include "svg.h"

/* Reading SVG files: going through the elements, and drawing them. */

#define MAX_STACK  0xA000 /* bytes. Elements that are deeper in each other are left out. */
#define MAX_TIME   8000   /* in milliseconds. What has not been drawn by then is left out. */
#define MAX_LINKS  8      /* from one gradient or pattern to the next */
#define MAX_LAYERS 24     /* above each other */

/* This keeps what it needs off the stack of those that call themselves, which is small. */
#define APART __attribute__((noinline))

/* Where something is drawn. */
struct place {
    struct svg_matrix matrix; /* to the pixels */
    struct svg_view view;
};

static uint64_t end_time;
static uintptr_t stack_start;
static int layer_count;

static void draw_node(struct svg_node *node, const struct svg_style *parent, struct place place);

bool svg_is_late(void)
{
    return uptime() > end_time;
}

/* Whether there are too many elements in each other. */
static bool is_deep(void)
{
    return stack_start - (uintptr_t)__builtin_frame_address(0) > MAX_STACK;
}

/* Get the style of an element, which has to be freed. */
static APART struct svg_style *new_style(const struct svg_node *node,
                                         const struct svg_style *parent, struct svg_view view)
{
    struct svg_style *style = svg_grow(NULL, 0, sizeof(*style));
    *style = svg_style(node, parent, view);
    return style;
}

static void draw_children(const struct svg_node *node, const struct svg_style *style,
                          struct place place)
{
    for (struct svg_node *child = node->first; child; child = child->next)
        draw_node(child, style, place);
}

static void free_path(struct svg_path *path)
{
    svg_free(path->points);
    svg_free(path->corners);
    svg_free(path->parts);
}

static void add_rectangle(float x, float y, float width, float height, struct svg_matrix matrix)
{
    struct svg_path path = { 0 };
    svg_move_to(&path, x, y);
    svg_line_to(&path, x + width, y);
    svg_line_to(&path, x + width, y + height);
    svg_line_to(&path, x, y + height);
    svg_add_path(&path, matrix);
    free_path(&path);
}

/* --- Coordinates ----------------------------------------------------------------- */

/* Make a viewBox such as "0 0 24 24" fit into an area. Without one, nothing changes. */
static struct svg_matrix fit_view(struct svg_text box, struct svg_text fit, float width,
                                  float height, struct svg_view *view)
{
    float n[4];
    for (int i = 0; i < 4; i++) {
        if (!svg_number(&box, &n[i])) {
            *view = (struct svg_view){ width, height };
            return SVG_IDENTITY;
        }
    }
    if (!(n[2] > 0) || !(n[3] > 0)) {
        *view = (struct svg_view){ width, height };
        return SVG_IDENTITY;
    }
    *view = (struct svg_view){ n[2], n[3] };
    float across = width / n[2], down = height / n[3], x = 0, y = 0;
    fit = svg_trim(fit);
    if (!svg_starts_with(fit, "none")) {
        bool is_slice = fit.length > 5 && svg_lower(fit.start[fit.length - 2]) == 'c';
        bool has_place = fit.length >= 8 && svg_lower(fit.start[0]) == 'x';
        char column = has_place ? svg_lower(fit.start[3]) : 'd'; /* as in xMin, xMid and xMax */
        char row = has_place ? svg_lower(fit.start[7]) : 'd';
        across = down = (across < down) != is_slice ? across : down;
        float left = width - across * n[2], top = height - down * n[3];
        x = column == 'n' ? 0 : column == 'x' ? left : left / 2;
        y = row == 'n' ? 0 : row == 'x' ? top : top / 2;
    }
    return (struct svg_matrix){ across, 0, 0, down, x - across * n[0], y - down * n[1] };
}

static struct svg_matrix moved(struct svg_matrix matrix, float x, float y)
{
    return svg_multiply(matrix, (struct svg_matrix){ 1, 0, 0, 1, x, y });
}

/* The area around all shapes below an element, in the coordinates of `matrix`. */
struct bounds {
    bool is_there;
    float left, top, right, bottom;
};

static struct bounds *text_bounds;

static void add_points(struct bounds *bounds, const struct svg_path *path, struct svg_matrix matrix)
{
    for (size_t i = 0; i < path->count; i++) {
        struct svg_point point = path->points[i];
        float x = matrix.a * point.x + matrix.c * point.y + matrix.e;
        float y = matrix.b * point.x + matrix.d * point.y + matrix.f;
        if (!bounds->is_there)
            *bounds = (struct bounds){ true, x, y, x, y };
        bounds->left = fminf(bounds->left, x);
        bounds->right = fmaxf(bounds->right, x);
        bounds->top = fminf(bounds->top, y);
        bounds->bottom = fmaxf(bounds->bottom, y);
    }
}

static void add_letters(const struct svg_path *path, const struct svg_style *style,
                        struct svg_matrix matrix)
{
    (void)style;
    add_points(text_bounds, path, matrix);
}

/* Add the shape of an element itself. */
static APART void add_own_bounds(struct bounds *bounds, const struct svg_node *node,
                                 const struct svg_style *style, const struct place *place)
{
    struct svg_path path = { .scale = 1 };
    if (node->tag == SVG_IMAGE) {
        float x = svg_size(node, "x", style, place->view, SVG_ACROSS, 0);
        float y = svg_size(node, "y", style, place->view, SVG_DOWN, 0);
        svg_move_to(&path, x, y);
        svg_line_to(&path, x + svg_size(node, "width", style, place->view, SVG_ACROSS, 0),
                    y + svg_size(node, "height", style, place->view, SVG_DOWN, 0));
    } else if (node->tag == SVG_TEXT) {
        text_bounds = bounds;
        svg_write(node, style, place->view, place->matrix, add_letters);
    } else {
        svg_shape(&path, node, style, place->view);
    }
    add_points(bounds, &path, place->matrix);
    free_path(&path);
}

static void add_bounds(struct bounds *bounds, const struct svg_node *node,
                       const struct svg_style *parent, struct place place, bool is_first)
{
    if (node->name.length == 0 || is_deep() || svg_is_late())
        return;
    struct svg_style *style = new_style(node, parent, place.view);
    if (!is_first)
        place.matrix = svg_multiply(place.matrix, svg_transform(style->transform));
    if (node->tag == SVG_G || node->tag == SVG_A) {
        for (const struct svg_node *child = node->first; child; child = child->next)
            add_bounds(bounds, child, style, place, false);
    } else if (node->tag == SVG_USE) {
        const struct svg_node *other = svg_follow(svg_attribute(node, "href"));
        place.matrix = moved(place.matrix, svg_size(node, "x", style, place.view, SVG_ACROSS, 0),
                             svg_size(node, "y", style, place.view, SVG_DOWN, 0));
        if (other)
            add_bounds(bounds, other, style, place, false);
    } else {
        add_own_bounds(bounds, node, style, &place);
    }
    svg_free(style);
}

/* For attributes that count in parts of the area of an element: where that is. Returns false if it
 * has none. */
static bool unit_matrix(const struct bounds *bounds, struct svg_matrix *matrix)
{
    float width = bounds->right - bounds->left, height = bounds->bottom - bounds->top;
    *matrix = (struct svg_matrix){ width, 0, 0, height, bounds->left, bounds->top };
    return bounds->is_there && width > 0 && height > 0;
}

/* --- Gradients and patterns --------------------------------------------------------- */

/* An attribute of a gradient or pattern, or of another one that it refers to. */
static struct svg_text linked_attribute(const struct svg_node *node, const char *name)
{
    for (int i = 0; node && i < MAX_LINKS; i++) {
        struct svg_text value = svg_attribute(node, name);
        if (value.length > 0)
            return value;
        node = svg_follow(svg_attribute(node, "href"));
    }
    return (struct svg_text){ "", 0 };
}

/* The first one that has something in it. */
static const struct svg_node *linked_content(const struct svg_node *node)
{
    for (int i = 0; node && i < MAX_LINKS; i++) {
        for (const struct svg_node *child = node->first; child; child = child->next) {
            if (child->name.length > 0)
                return node;
        }
        node = svg_follow(svg_attribute(node, "href"));
    }
    return NULL;
}

/* Get all colours of a gradient. Returns false if there are none. */
static bool read_stops(const struct svg_node *node, const struct svg_style *user,
                       struct svg_view view, uint32_t steps[SVG_STEPS])
{
    struct svg_style first = svg_first_style();
    first.colour = user->colour;
    float last = 0;
    uint32_t colour = 0;
    int filled = 0;
    bool has_some = false;
    node = linked_content(node);
    for (const struct svg_node *stop = node ? node->first : NULL; stop; stop = stop->next) {
        if (stop->tag != SVG_STOP)
            continue;
        struct svg_style style = svg_style(stop, &first, view);
        float offset = svg_fraction(svg_attribute(stop, "offset"), 0);
        offset = offset > 1 ? 1 : !(offset > last) ? last : offset;
        uint32_t next = style.stop_colour;
        uint32_t opacity = (uint32_t)((float)(next >> 24) * style.stop_opacity + 0.5f);
        next = (next & 0xFFFFFF) | opacity << 24;
        for (; filled < SVG_STEPS && (float)filled <= offset * (SVG_STEPS - 1); filled++) {
            float at = offset > last ? ((float)filled / (SVG_STEPS - 1) - last) / (offset - last)
                                     : 1;
            uint32_t parts[4];
            for (int i = 0; i < 4; i++) {
                float a = (float)((has_some ? colour : next) >> (8 * i) & 0xFF);
                float b = (float)(next >> (8 * i) & 0xFF);
                parts[i] = (uint32_t)(a + (b - a) * (at < 0 ? 0 : at > 1 ? 1 : at) + 0.5f);
            }
            steps[filled] = picture_colour(parts[2], parts[1], parts[0], parts[3]);
        }
        colour = next;
        last = offset;
        has_some = true;
    }
    for (; filled < SVG_STEPS && has_some; filled++)
        steps[filled] = picture_colour(colour >> 16 & 0xFF, colour >> 8 & 0xFF, colour & 0xFF,
                                       colour >> 24);
    return has_some;
}

static float gradient_size(const struct svg_node *node, const char *name,
                           const struct svg_style *style, struct svg_view view,
                           enum svg_direction direction, float other)
{
    svg_length(linked_attribute(node, name), style, view, direction, &other);
    return other;
}

static bool make_gradient(const struct svg_node *node, const struct svg_style *style,
                          struct svg_view view, const struct bounds *bounds,
                          struct svg_matrix matrix, struct svg_source *source)
{
    static uint32_t steps[SVG_STEPS];
    if (!read_stops(node, style, view, steps))
        return false;
    if (!svg_text_is(linked_attribute(node, "gradientunits"), "userspaceonuse")) {
        struct svg_matrix units;
        if (!unit_matrix(bounds, &units))
            return false;
        matrix = svg_multiply(matrix, units);
        view = (struct svg_view){ 1, 1 };
    }
    matrix = svg_multiply(matrix, svg_transform(linked_attribute(node, "gradienttransform")));
    struct svg_text spread = linked_attribute(node, "spreadmethod");
    source->spread = svg_text_is(spread, "repeat") ? SVG_REPEAT
                   : svg_text_is(spread, "reflect") ? SVG_REFLECT : SVG_PAD;
    source->steps = steps;
    struct svg_matrix own;
    if (node->tag == SVG_LINEAR_GRADIENT) {
        float x = gradient_size(node, "x1", style, view, SVG_ACROSS, 0);
        float y = gradient_size(node, "y1", style, view, SVG_DOWN, 0);
        float across = gradient_size(node, "x2", style, view, SVG_ACROSS, view.width) - x;
        float down = gradient_size(node, "y2", style, view, SVG_DOWN, 0) - y;
        own = (struct svg_matrix){ across, down, -down, across, x, y };
        source->kind = SVG_LINEAR;
    } else {
        float x = gradient_size(node, "cx", style, view, SVG_ACROSS, view.width / 2);
        float y = gradient_size(node, "cy", style, view, SVG_DOWN, view.height / 2);
        struct svg_text half = { "50%", 3 };
        float radius = 0;
        svg_length(half, style, view, SVG_DIAGONAL, &radius);
        radius = gradient_size(node, "r", style, view, SVG_DIAGONAL, radius);
        float fx = gradient_size(node, "fx", style, view, SVG_ACROSS, x) - x;
        float fy = gradient_size(node, "fy", style, view, SVG_DOWN, y) - y;
        float distance = sqrtf(fx * fx + fy * fy), most = radius * 0.999f;
        float factor = (distance > most ? most / distance : 1) / radius; /* it stays inside */
        own = (struct svg_matrix){ radius, 0, 0, radius, x, y };
        source->kind = SVG_RADIAL;
        source->focus_x = radius > 0 ? fx * factor : 0;
        source->focus_y = radius > 0 ? fy * factor : 0;
    }
    if (own.a == 0 && own.b == 0) { /* there is no room for the other colours */
        source->kind = SVG_LINEAR;
        source->spread = SVG_PAD;
        source->matrix = (struct svg_matrix){ 0, 0, 0, 0, 1, 0 };
        return true;
    }
    return svg_invert(svg_multiply(matrix, own), &source->matrix);
}

/* Draw a tile of a pattern, which is repeated then. The result has to be freed. */
static uint32_t *make_pattern(struct svg_node *node, const struct svg_style *style,
                              const struct bounds *bounds, struct place place,
                              struct svg_source *source)
{
    const struct svg_node *content = linked_content(node);
    struct svg_matrix matrix = place.matrix, units = SVG_IDENTITY;
    struct svg_view view = place.view;
    bool has_units = unit_matrix(bounds, &units);
    if (!content || node->is_used || is_deep())
        return NULL;
    bool is_own = svg_text_is(linked_attribute(node, "patternunits"), "userspaceonuse");
    if (!is_own && !has_units)
        return NULL;
    if (!is_own)
        view = (struct svg_view){ 1, 1 };
    float x = gradient_size(node, "x", style, view, SVG_ACROSS, 0);
    float y = gradient_size(node, "y", style, view, SVG_DOWN, 0);
    float width = gradient_size(node, "width", style, view, SVG_ACROSS, 0);
    float height = gradient_size(node, "height", style, view, SVG_DOWN, 0);
    if (!is_own) {
        x = units.e + x * units.a;
        y = units.f + y * units.d;
        width *= units.a;
        height *= units.d;
    }
    if (!(width > 0) || !(height > 0))
        return NULL;
    matrix = svg_multiply(matrix, svg_transform(linked_attribute(node, "patterntransform")));
    matrix = moved(matrix, x, y);

    /* It gets as many pixels as it has on the picture. */
    float across = width * sqrtf(matrix.a * matrix.a + matrix.b * matrix.b);
    float down = height * sqrtf(matrix.c * matrix.c + matrix.d * matrix.d);
    struct svg_canvas before = svg_canvas;
    int columns = !(across < (float)before.width) ? before.width : (int)(across + 0.999f);
    int rows = !(down < (float)before.height) ? before.height : (int)(down + 0.999f);
    columns = columns < 1 ? 1 : columns;
    rows = rows < 1 ? 1 : rows;
    struct svg_matrix to_pixels = { (float)columns / width, 0, 0, (float)rows / height, 0, 0 };
    struct svg_matrix back;
    if (!svg_invert(to_pixels, &back) ||
        !svg_invert(svg_multiply(matrix, back), &source->matrix))
        return NULL;
    struct place inside = { to_pixels, place.view };
    struct svg_text box = linked_attribute(node, "viewbox");
    if (box.length > 0) {
        struct svg_text fit = linked_attribute(node, "preserveaspectratio");
        inside.matrix = svg_multiply(to_pixels, fit_view(box, fit, width, height, &inside.view));
    } else if (svg_text_is(linked_attribute(node, "patterncontentunits"), "objectboundingbox")) {
        if (!has_units)
            return NULL;
        units.e = units.f = 0;
        inside.matrix = svg_multiply(to_pixels, units);
    }
    svg_canvas.width = columns;
    svg_canvas.height = rows;
    svg_canvas.mask = NULL;
    struct svg_layer *layer = svg_canvas.layer = svg_layer_new();
    struct svg_style first = svg_first_style();
    first.colour = style->colour;
    node->is_used = true;
    first = svg_style(content, &first, inside.view);
    draw_children(content, &first, inside);
    node->is_used = false;
    svg_canvas = before;
    source->kind = SVG_PICTURE;
    source->pixels = layer->pixels;
    source->width = columns;
    source->height = rows;
    source->repeats = true;
    return layer->pixels;
}

/* --- Shapes ------------------------------------------------------------------------- */

/* Draw either what is inside of a shape, or its border. */
static APART void paint(const struct svg_path *path, const struct svg_style *style,
                        struct place place, const struct bounds *bounds, bool is_stroke,
                        float opacity)
{
    const struct svg_paint *with = is_stroke ? &style->stroke : &style->fill;
    struct svg_source source = { .kind = SVG_COLOUR, .colour = with->colour };
    source.opacity = opacity * (is_stroke ? style->stroke_opacity : style->fill_opacity);
    if (with->kind == SVG_PAINT_NONE || source.opacity <= 0 ||
        (is_stroke && !(style->stroke_width > 0)))
        return;
    uint32_t *tile = NULL;
    if (with->kind == SVG_PAINT_NODE && with->node) {
        bool is_done = false;
        if (with->node->tag == SVG_PATTERN)
            is_done = (tile = make_pattern((struct svg_node *)with->node, style, bounds, place,
                                           &source)) != NULL;
        else if (with->node->tag == SVG_LINEAR_GRADIENT || with->node->tag == SVG_RADIAL_GRADIENT)
            is_done = make_gradient(with->node, style, place.view, bounds, place.matrix, &source);
        if (!is_done)
            source.kind = SVG_COLOUR; /* the one that is there for this case */
    }
    if (source.kind != SVG_COLOUR || source.colour >> 24 > 0) {
        if (is_stroke)
            svg_add_stroke(path, style, place.view, place.matrix);
        else
            svg_add_path(path, place.matrix);
        svg_fill(!is_stroke && style->fill_even_odd, &source);
    }
    svg_free(tile);
}

static APART void paint_both(const struct svg_path *path, const struct svg_style *style,
                             struct place place, float opacity)
{
    struct bounds bounds = { 0 };
    float width, height;
    if (svg_bounds(path, &bounds.left, &bounds.top, &width, &height)) {
        bounds.right = bounds.left + width;
        bounds.bottom = bounds.top + height;
        bounds.is_there = true;
    }
    paint(path, style, place, &bounds, style->stroke_first, opacity);
    paint(path, style, place, &bounds, !style->stroke_first, opacity);
}

static APART void draw_marker(struct svg_node *node, const struct svg_style *user,
                              struct place place, struct svg_point at, struct svg_point direction,
                              bool is_start)
{
    if (!node || node->tag != SVG_MARKER || node->is_used || is_deep())
        return;
    struct svg_style style = svg_first_style();
    style = svg_style(node, &style, place.view);
    struct svg_text orient = svg_attribute(node, "orient");
    float angle = 0, size = svg_text_is(svg_attribute(node, "markerunits"), "userspaceonuse")
                                ? 1 : user->stroke_width;
    bool is_auto = svg_starts_with(orient, "auto");
    if (!is_auto)
        svg_number(&orient, &angle);
    float cosine = cosf(angle * (float)(M_PI / 180)), sine = sinf(angle * (float)(M_PI / 180));
    if (is_auto && (direction.x != 0 || direction.y != 0)) {
        bool is_reversed = is_start && svg_text_is(orient, "auto-start-reverse");
        cosine = is_reversed ? -direction.x : direction.x;
        sine = is_reversed ? -direction.y : direction.y;
    }
    float width = svg_size(node, "markerwidth", &style, place.view, SVG_ACROSS, 3);
    float height = svg_size(node, "markerheight", &style, place.view, SVG_DOWN, 3);
    cosine *= size;
    sine *= size;
    struct svg_matrix turn = { cosine, sine, -sine, cosine, at.x, at.y };
    struct svg_view view;
    struct svg_matrix fit = fit_view(svg_attribute(node, "viewbox"),
                                     svg_attribute(node, "preserveaspectratio"), width, height,
                                     &view);
    float x = svg_size(node, "refx", &style, view, SVG_ACROSS, 0);
    float y = svg_size(node, "refy", &style, view, SVG_DOWN, 0);
    if (!(width > 0) || !(height > 0) || !(size > 0))
        return;
    place.matrix = svg_multiply(place.matrix, turn);
    place.matrix = moved(place.matrix, -(fit.a * x + fit.e), -(fit.d * y + fit.f));
    const struct svg_mask *before = svg_canvas.mask;
    struct svg_mask *mask = NULL;
    if (!svg_text_is(svg_attribute(node, "overflow"), "visible")) {
        add_rectangle(0, 0, width, height, place.matrix);
        svg_canvas.mask = mask = svg_fill_mask(false);
    }
    place.matrix = svg_multiply(place.matrix, fit);
    place.view = view;
    node->is_used = true;
    draw_children(node, &style, place);
    node->is_used = false;
    svg_canvas.mask = before;
    if (mask)
        svg_mask_free(mask);
}

static struct svg_point direction_of(struct svg_point from, struct svg_point to)
{
    float x = to.x - from.x, y = to.y - from.y, length = sqrtf(x * x + y * y);
    return length > 0 && isfinite(length) ? (struct svg_point){ x / length, y / length }
                                          : (struct svg_point){ 0, 0 };
}

/* Draw the arrows and so on at the corners of a path. */
static APART void draw_markers(const struct svg_path *path, const struct svg_style *style,
                               struct place place)
{
    struct svg_node *first = svg_follow(style->marker_start);
    struct svg_node *middle = svg_follow(style->marker_middle);
    struct svg_node *end = svg_follow(style->marker_end);
    for (size_t part = 0; part < path->part_count && (first || middle || end); part++) {
        size_t start = path->parts[part].start, stop = svg_part_end(path, part);
        bool is_closed = path->parts[part].is_closed;
        for (size_t i = start; i < stop + is_closed && !svg_is_late(); i++) {
            size_t here = i < stop ? i : start;
            bool is_first = i == start && part == 0;
            bool is_last = i == stop + is_closed - 1 && part + 1 == path->part_count;
            if (!path->corners[here])
                continue;
            struct svg_point at = path->points[here], in = { 0 }, out = { 0 };
            if (i > start)
                in = direction_of(path->points[i - 1], at);
            else if (is_closed)
                in = direction_of(path->points[stop - 1], at);
            if (i + 1 < stop + is_closed)
                out = direction_of(at, path->points[i + 1 < stop ? i + 1 : start]);
            else if (is_closed)
                out = direction_of(at, path->points[start + 1 < stop ? start + 1 : start]);
            struct svg_point both = direction_of((struct svg_point){ 0, 0 },
                                                 (struct svg_point){ in.x + out.x, in.y + out.y });
            if (is_first)
                draw_marker(first, style, place, at, both, true);
            if (!is_first && !is_last)
                draw_marker(middle, style, place, at, both, false);
            if (is_last)
                draw_marker(end, style, place, at, both, false);
        }
    }
}

/* What the letters of a text are drawn with. */
static struct place text_place;
static float text_opacity;

static void draw_letters(const struct svg_path *path, const struct svg_style *style,
                         struct svg_matrix matrix)
{
    struct place place = text_place;
    float opacity = text_opacity;
    place.matrix = matrix;
    paint_both(path, style, place, opacity);
    text_place = place;
    text_opacity = opacity;
}

/* --- Pictures in the file ---------------------------------------------------------------- */

static int base64_value(char c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    return c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' || c == '-' ? 62
         : c == '/' || c == '_' ? 63 : -1;
}

static APART void draw_image(const struct svg_node *node, const struct svg_style *style,
                             struct place place, float opacity)
{
    struct svg_text address = svg_trim(svg_attribute(node, "href"));
    if (!svg_starts_with(address, "data:")) /* other files are not loaded */
        return;
    struct svg_text type = svg_until(&address, ',');
    if (type.length < 7 || !svg_text_is((struct svg_text){ type.start + type.length - 7, 7 },
                                        ";base64"))
        return;
    uint8_t *data = svg_grow(NULL, 0, address.length + 1);
    size_t length = 0;
    uint32_t bits = 0;
    int bit_count = 0;
    for (size_t i = 0; i < address.length; i++) {
        int value = base64_value(address.start[i]);
        if (value < 0)
            continue;
        bits = bits << 6 | (uint32_t)value;
        bit_count += 6;
        if (bit_count >= 8) {
            bit_count -= 8;
            data[length++] = (uint8_t)(bits >> bit_count);
        }
    }
    float x = svg_size(node, "x", style, place.view, SVG_ACROSS, 0);
    float y = svg_size(node, "y", style, place.view, SVG_DOWN, 0);
    float width = svg_size(node, "width", style, place.view, SVG_ACROSS, -1);
    float height = svg_size(node, "height", style, place.view, SVG_DOWN, -1);
    float scale = svg_scale(place.matrix);
    float across = width * scale, down = height * scale; /* in pixels */
    bool has_size = across >= 1 && down >= 1 && across < 10000 && down < 10000;
    static struct sink sink;
    /* Another SVG file in it would need all that we use now. */
    bool is_usable = length > 0 && !svg_is(data, length) &&
                     !picture_decode(data, length, has_size ? (int)across : 0,
                                     has_size ? (int)down : 0, false, &sink);
    svg_free(data);
    if (!is_usable)
        return;
    const struct decoded *picture = &sink.picture;
    float own_width = (float)picture->width, own_height = (float)picture->height;
    if (width < 0)
        width = height < 0 ? own_width : height * own_width / own_height;
    if (height < 0)
        height = width * own_height / own_width;
    char text[64];
    struct svg_view view;
    snprintf(text, sizeof(text), "0 0 %d %d", picture->width, picture->height);
    struct svg_matrix fit = fit_view((struct svg_text){ text, strlen(text) },
                                     svg_attribute(node, "preserveaspectratio"), width, height,
                                     &view);
    struct svg_matrix matrix = svg_multiply(moved(place.matrix, x, y), fit);
    float factor = (float)picture->factor;
    struct svg_source source = { .kind = SVG_PICTURE, .opacity = opacity, .pixels = sink.pixels,
                                 .width = picture->stored_width,
                                 .height = picture->stored_height };
    const struct svg_mask *before = svg_canvas.mask;
    struct svg_mask *mask = NULL;
    if (width > 0 && height > 0 &&
        svg_invert(svg_multiply(matrix, (struct svg_matrix){ factor, 0, 0, factor, 0, 0 }),
                   &source.matrix)) {
        if (fit.e < 0 || fit.f < 0) { /* it is larger than the room for it */
            add_rectangle(x, y, width, height, place.matrix);
            svg_canvas.mask = mask = svg_fill_mask(false);
        }
        add_rectangle(0, 0, own_width, own_height, matrix);
        svg_fill(false, &source);
    }
    svg_canvas.mask = before;
    if (mask)
        svg_mask_free(mask);
    free(sink.pixels);
}

/* --- Masks --------------------------------------------------------------------------------- */

static struct svg_mask *collected; /* what has been found of a clip path */

static void collect(bool is_even_odd)
{
    struct svg_mask *mask = svg_fill_mask(is_even_odd);
    if (collected)
        svg_join_masks(collected, mask);
    else
        collected = mask;
}

static void clip_letters(const struct svg_path *path, const struct svg_style *style,
                         struct svg_matrix matrix)
{
    (void)style;
    svg_add_path(path, matrix);
    collect(false);
}

static struct svg_mask *make_clip(struct svg_node *node, const struct svg_style *user,
                                  const struct svg_node *element, struct place place);

static void collect_clip(const struct svg_node *node, const struct svg_style *parent,
                         struct place place)
{
    for (const struct svg_node *child = node->first; child; child = child->next) {
        struct svg_style style;
        struct place inside = place;
        const struct svg_node *shape = child;
        if (child->name.length == 0 || svg_is_late())
            continue;
        style = svg_style(child, parent, place.view);
        inside.matrix = svg_multiply(place.matrix, svg_transform(style.transform));
        if (child->tag == SVG_USE) {
            shape = svg_follow(svg_attribute(child, "href"));
            if (!shape)
                continue;
            inside.matrix = moved(inside.matrix,
                                  svg_size(child, "x", &style, place.view, SVG_ACROSS, 0),
                                  svg_size(child, "y", &style, place.view, SVG_DOWN, 0));
            style = svg_style(shape, &style, place.view);
            inside.matrix = svg_multiply(inside.matrix, svg_transform(style.transform));
        }
        if (style.is_none || style.is_hidden)
            continue;
        const struct svg_mask *before = svg_canvas.mask;
        struct svg_node *other = svg_follow(style.clip_path);
        struct svg_mask *mask = NULL;
        if (other && other->tag == SVG_CLIP_PATH) {
            struct svg_mask *kept = collected;
            svg_canvas.mask = mask = make_clip(other, &style, shape, inside);
            collected = kept;
        }
        struct svg_path path = { .scale = svg_scale(inside.matrix) };
        if (shape->tag == SVG_TEXT) {
            svg_write(shape, &style, place.view, inside.matrix, clip_letters);
        } else if (svg_shape(&path, shape, &style, place.view)) {
            svg_add_path(&path, inside.matrix);
            collect(style.clip_even_odd);
        }
        free_path(&path);
        svg_canvas.mask = before;
        if (mask)
            svg_mask_free(mask);
    }
}

/* Where something is moved to if the attribute says that it counts in parts of an element. */
static bool apply_units(const struct svg_node *element, const struct svg_style *style,
                        struct place *place)
{
    struct bounds bounds = { 0 };
    struct svg_matrix units;
    struct place own = { SVG_IDENTITY, place->view };
    add_bounds(&bounds, element, style, own, true);
    if (!unit_matrix(&bounds, &units))
        return false;
    place->matrix = svg_multiply(place->matrix, units);
    return true;
}

static APART struct svg_mask *make_clip(struct svg_node *node, const struct svg_style *user,
                                        const struct svg_node *element, struct place place)
{
    struct svg_style style = svg_first_style();
    collected = NULL;
    style = svg_style(node, &style, place.view);
    bool is_usable = !node->is_used && !is_deep();
    if (is_usable && svg_text_is(svg_attribute(node, "clippathunits"), "objectboundingbox"))
        is_usable = apply_units(element, user, &place);
    if (is_usable) {
        const struct svg_mask *before = svg_canvas.mask;
        struct svg_node *other = svg_follow(style.clip_path);
        struct svg_mask *mask = NULL;
        node->is_used = true;
        if (other && other->tag == SVG_CLIP_PATH)
            svg_canvas.mask = mask = make_clip(other, user, element, place);
        collected = NULL;
        place.matrix = svg_multiply(place.matrix, svg_transform(style.transform));
        collect_clip(node, &style, place);
        node->is_used = false;
        svg_canvas.mask = before;
        if (mask)
            svg_mask_free(mask);
    }
    if (!collected)
        collect(false); /* nothing at all */
    struct svg_mask *result = collected;
    collected = NULL;
    return result;
}

static APART struct svg_mask *make_mask(struct svg_node *node, const struct svg_style *user,
                                        const struct svg_node *element, struct place place)
{
    struct svg_style style = svg_first_style();
    struct svg_canvas before = svg_canvas;
    struct place whole = place;
    struct svg_view view = place.view;
    bool is_usable = true;
    style = svg_style(node, &style, place.view);
    if (!svg_text_is(svg_attribute(node, "maskunits"), "userspaceonuse")) {
        is_usable = apply_units(element, user, &whole);
        view = (struct svg_view){ 1, 1 };
    }
    if (is_usable)
        add_rectangle(svg_size(node, "x", &style, view, SVG_ACROSS, -0.1f * view.width),
                      svg_size(node, "y", &style, view, SVG_DOWN, -0.1f * view.height),
                      svg_size(node, "width", &style, view, SVG_ACROSS, 1.2f * view.width),
                      svg_size(node, "height", &style, view, SVG_DOWN, 1.2f * view.height),
                      whole.matrix);
    struct svg_mask *area = svg_fill_mask(false);
    svg_canvas.mask = area;
    svg_canvas.layer = svg_layer_new();
    if (is_usable && svg_text_is(svg_attribute(node, "maskcontentunits"), "objectboundingbox"))
        is_usable = apply_units(element, user, &place);
    if (is_usable) {
        node->is_used = true;
        draw_children(node, &style, place);
        node->is_used = false;
    }
    struct svg_layer *layer = svg_canvas.layer;
    svg_canvas = before;
    struct svg_text type = svg_attribute(node, "mask-type");
    struct svg_mask *mask = svg_mask_from(layer, svg_text_is(type, "alpha"));
    svg_layer_free(layer);
    svg_mask_free(area);
    return mask;
}

/* --- Elements ------------------------------------------------------------------------------- */

/* Draw something that has a coordinate system of its own in an area. */
static APART void draw_view(const struct svg_node *node, const struct svg_style *style,
                            struct place place, float x, float y, float width, float height)
{
    if (!(width > 0) || !(height > 0))
        return;
    const struct svg_mask *before = svg_canvas.mask;
    struct svg_mask *mask = NULL;
    if (!svg_text_is(svg_attribute(node, "overflow"), "visible")) {
        add_rectangle(x, y, width, height, place.matrix);
        svg_canvas.mask = mask = svg_fill_mask(false);
    }
    place.matrix = svg_multiply(moved(place.matrix, x, y),
                                fit_view(svg_attribute(node, "viewbox"),
                                         svg_attribute(node, "preserveaspectratio"), width, height,
                                         &place.view));
    draw_children(node, style, place);
    svg_canvas.mask = before;
    if (mask)
        svg_mask_free(mask);
}

static APART void draw_use(const struct svg_node *node, const struct svg_style *style,
                           struct place place)
{
    struct svg_node *other = svg_follow(svg_attribute(node, "href"));
    if (!other || other->is_used)
        return;
    float x = svg_size(node, "x", style, place.view, SVG_ACROSS, 0);
    float y = svg_size(node, "y", style, place.view, SVG_DOWN, 0);
    place.matrix = moved(place.matrix, x, y);
    other->is_used = true;
    if (other->tag == SVG_SYMBOL || other->tag == SVG_SVG) {
        struct svg_style own = svg_style(other, style, place.view);
        float width = svg_size(other, "width", &own, place.view, SVG_ACROSS, place.view.width);
        float height = svg_size(other, "height", &own, place.view, SVG_DOWN, place.view.height);
        if (!own.is_none)
            draw_view(other, &own, place, 0, 0,
                      svg_size(node, "width", style, place.view, SVG_ACROSS, width),
                      svg_size(node, "height", style, place.view, SVG_DOWN, height));
    } else {
        draw_node(other, style, place);
    }
    other->is_used = false;
}

static APART void draw_shape(const struct svg_node *node, const struct svg_style *style,
                             struct place place, float opacity)
{
    struct svg_path path = { .scale = svg_scale(place.matrix) };
    if (!style->is_hidden && svg_shape(&path, node, style, place.view)) {
        paint_both(&path, style, place, opacity);
        if (node->tag != SVG_RECT && node->tag != SVG_CIRCLE && node->tag != SVG_ELLIPSE)
            draw_markers(&path, style, place);
    }
    free_path(&path);
}

/* Draw what an element consists of. */
static void draw_content(const struct svg_node *node, const struct svg_style *style,
                         struct place place, float opacity)
{
    switch (node->tag) {
    case SVG_SVG:
        draw_view(node, style, place, svg_size(node, "x", style, place.view, SVG_ACROSS, 0),
                  svg_size(node, "y", style, place.view, SVG_DOWN, 0),
                  svg_size(node, "width", style, place.view, SVG_ACROSS, place.view.width),
                  svg_size(node, "height", style, place.view, SVG_DOWN, place.view.height));
        break;
    case SVG_G:
    case SVG_A:
        draw_children(node, style, place);
        break;
    case SVG_SWITCH: /* one of them, and we know no language better than others */
        for (struct svg_node *child = node->first; child; child = child->next) {
            if (child->tag != SVG_OTHER && svg_attribute(child, "systemlanguage").length == 0 &&
                svg_attribute(child, "requiredextensions").length == 0) {
                draw_node(child, style, place);
                break;
            }
        }
        break;
    case SVG_USE:
        draw_use(node, style, place);
        break;
    case SVG_IMAGE:
        if (!style->is_hidden)
            draw_image(node, style, place, opacity);
        break;
    case SVG_TEXT:
        text_place = place;
        text_opacity = opacity;
        svg_write(node, style, place.view, place.matrix, draw_letters);
        break;
    default:
        draw_shape(node, style, place, opacity);
    }
}

/* Whether nothing in it overlaps, so that each part can have the opacity of the whole. */
static bool is_single(const struct svg_node *node, const struct svg_style *style)
{
    bool has_both = style->fill.kind != SVG_PAINT_NONE && style->stroke.kind != SVG_PAINT_NONE;
    bool has_markers = style->marker_start.length + style->marker_middle.length +
                       style->marker_end.length > 0;
    return node->tag == SVG_IMAGE || (!has_both && !has_markers && node->tag != SVG_TEXT &&
                                      node->tag != SVG_G && node->tag != SVG_A &&
                                      node->tag != SVG_USE && node->tag != SVG_SVG &&
                                      node->tag != SVG_SWITCH);
}

static APART void apply_filter(const struct svg_node *filter, const struct svg_node *node,
                               const struct svg_style *style, const struct place *place)
{
    struct bounds bounds = { 0 };
    struct svg_matrix units;
    struct place own = { SVG_IDENTITY, place->view };
    add_bounds(&bounds, node, style, own, true);
    bool has_units = unit_matrix(&bounds, &units);
    svg_filter(filter, svg_canvas.layer, place->view, place->matrix, has_units ? &units : NULL);
}

/* Draw an element that is not simply on top of what is there. */
static APART void draw_with_effects(const struct svg_node *node, const struct svg_style *style,
                                    const struct place *place)
{
    struct svg_node *clip = svg_follow(style->clip_path), *by = svg_follow(style->mask);
    struct svg_node *filter = svg_follow(style->filter);
    bool is_filtered = filter && filter->tag == SVG_FILTER;
    struct svg_canvas before = svg_canvas;
    struct svg_mask *clipped = NULL, *mask = NULL;
    if (clip && clip->tag == SVG_CLIP_PATH)
        svg_canvas.mask = clipped = make_clip(clip, style, node, *place);
    bool has_layer = is_filtered || style->blend ||
                     (style->opacity < 1 && !is_single(node, style)) ||
                     (by && by->tag == SVG_MASK && !by->is_used);
    has_layer &= layer_count < MAX_LAYERS;
    if (has_layer) {
        struct svg_canvas outside = svg_canvas;
        layer_count++;
        svg_canvas.layer = svg_layer_new();
        svg_canvas.mask = NULL; /* that is for all of it */
        draw_content(node, style, *place, 1);
        struct svg_layer *layer = svg_canvas.layer;
        if (is_filtered)
            apply_filter(filter, node, style, place);
        svg_canvas = outside;
        if (by && by->tag == SVG_MASK && !by->is_used)
            svg_canvas.mask = mask = make_mask(by, style, node, *place);
        svg_layer_draw(layer, style->opacity, style->blend);
        svg_layer_free(layer);
        layer_count--;
    } else {
        draw_content(node, style, *place, style->opacity);
    }
    svg_canvas = before;
    if (clipped)
        svg_mask_free(clipped);
    if (mask)
        svg_mask_free(mask);
}

static void draw_node(struct svg_node *node, const struct svg_style *parent, struct place place)
{
    switch (node->tag) {
    case SVG_OTHER: case SVG_CLIP_PATH: case SVG_DEFS: case SVG_FILTER: case SVG_LINEAR_GRADIENT:
    case SVG_MARKER: case SVG_MASK: case SVG_PATTERN: case SVG_RADIAL_GRADIENT: case SVG_STOP:
    case SVG_STYLE: case SVG_SYMBOL: case SVG_TEXT_PATH: case SVG_TSPAN:
        return;
    default:
        break;
    }
    if (is_deep() || svg_is_late())
        return;
    struct svg_style *style = new_style(node, parent, place.view);
    struct svg_matrix moving = svg_transform(style->transform), unused;
    place.matrix = svg_multiply(place.matrix, moving);
    if (style->is_none || style->opacity <= 0 || !svg_invert(place.matrix, &unused)) {
        svg_free(style);
        return;
    }

    if (style->clip_path.length + style->mask.length + style->filter.length > 0 ||
        style->opacity < 1 || style->blend)
        draw_with_effects(node, style, &place);
    else
        draw_content(node, style, place, 1);
    svg_free(style);
}

/* --- All of it --------------------------------------------------------------------------------- */

static struct {
    const uint8_t *data;
    size_t length;
    struct sink *sink;
    bool has_picture;
} work;

/* Read the width or height of the picture. Returns false if it is missing, or a percentage. */
static bool read_side(struct svg_text text, float *side)
{
    struct svg_style style = svg_first_style();
    text = svg_trim(text);
    if (text.length == 0 || text.start[text.length - 1] == '%')
        return false;
    return svg_length(text, &style, (struct svg_view){ 0, 0 }, SVG_ACROSS, side) && *side > 0;
}

/* Find out how large the picture is if nobody wants something else. */
static void find_size(struct svg_text across, struct svg_text down, struct svg_text box,
                      float *width, float *height, bool *lacks_size)
{
    float n[4] = { 0 };
    bool has_box = svg_number(&box, &n[0]) && svg_number(&box, &n[1]) && svg_number(&box, &n[2]) &&
                   svg_number(&box, &n[3]) && n[2] > 0 && n[3] > 0;
    bool has_width = read_side(across, width), has_height = read_side(down, height);
    *lacks_size = false;
    if (has_width && has_height)
        return;
    if (!has_box) {
        *width = has_width ? *width : 300;
        *height = has_height ? *height : 150;
    } else if (has_width) {
        *height = *width * n[3] / n[2];
    } else if (has_height) {
        *width = *height * n[2] / n[3];
    } else {
        bool is_wide = n[2] > 2 * n[3];
        *width = is_wide ? 300 : 150 * n[2] / n[3];
        *height = is_wide ? 300 * n[3] / n[2] : 150;
        *lacks_size = true;
    }
}

static int to_pixels(float size)
{
    return !(size < 30000) ? 30000 : size < 1 ? 1 : (int)(size + 0.5f);
}

void svg_natural_size(const char *width, const char *height, const char *box, int *pixels_across,
                      int *pixels_down, bool *lacks_size)
{
    float across, down;
    find_size((struct svg_text){ width, width ? strlen(width) : 0 },
              (struct svg_text){ height, height ? strlen(height) : 0 },
              (struct svg_text){ box, box ? strlen(box) : 0 }, &across, &down, lacks_size);
    *pixels_across = to_pixels(across);
    *pixels_down = to_pixels(down);
}

static void draw_all(void)
{
    struct decoded *picture = &work.sink->picture;
    struct svg_node *root = svg_parse((const char *)work.data, work.length);
    if (!root)
        return;
    float width, height;
    bool lacks_size;
    find_size(svg_attribute(root, "width"), svg_attribute(root, "height"),
              svg_attribute(root, "viewbox"), &width, &height, &lacks_size);
    int across = picture->stored_width, down = picture->stored_height; /* what is wanted */
    if (across <= 0 || down <= 0) {
        across = to_pixels(width);
        down = to_pixels(height);
    }
    while ((int64_t)across * down > MAX_PIXELS) {
        across = across * 9 / 10 + 1;
        down = down * 9 / 10 + 1;
    }
    *picture = (struct decoded){
        .width = to_pixels(width), .height = to_pixels(height), .stored_width = across,
        .stored_height = down, .factor = 1, .is_drawing = true, .lacks_size = lacks_size,
    };
    work.sink->pixels = memory_get((size_t)across * (size_t)down * sizeof(uint32_t), true);
    if (!work.sink->pixels) {
        work.sink->lacks_memory = true;
        return;
    }
    memset(work.sink->pixels, 0, (size_t)across * (size_t)down * sizeof(uint32_t));
    work.has_picture = true;

    struct svg_layer layer = { .pixels = work.sink->pixels };
    svg_fill_start(across, down);
    svg_canvas.layer = &layer;
    svg_read_sheets(root);
    struct svg_style style = svg_first_style();
    struct place place;
    place.matrix = fit_view(svg_attribute(root, "viewbox"),
                            svg_attribute(root, "preserveaspectratio"), (float)across, (float)down,
                            &place.view);
    /* Without a viewBox, all of it gets larger, unless it is a part of a page. */
    struct svg_text zoom = svg_attribute(root, "data-zoom"), box = svg_attribute(root, "viewbox");
    if (svg_trim(box).length == 0) {
        float percent = 0;
        bool is_part = svg_number(&zoom, &percent) && percent > 0;
        place.matrix = (struct svg_matrix){ is_part ? percent / 100 : (float)across / width, 0, 0,
                                            is_part ? percent / 100 : (float)down / height, 0, 0 };
        place.view = (struct svg_view){ (float)across / place.matrix.a,
                                        (float)down / place.matrix.d };
    }
    style = svg_style(root, &style, place.view);
    root->is_used = true;
    if (style.is_none)
        return;
    if (style.opacity < 1)
        svg_canvas.layer = svg_layer_new();
    draw_children(root, &style, place);
    if (style.opacity < 1) {
        struct svg_layer *drawn = svg_canvas.layer;
        svg_canvas.layer = &layer;
        svg_layer_draw(drawn, style.opacity, 0);
    }
}

const char *svg_decode(const uint8_t *data, size_t length, struct sink *sink)
{
    work.data = data;
    work.length = length;
    work.sink = sink;
    work.has_picture = false;
    end_time = uptime() + MAX_TIME;
    stack_start = (uintptr_t)__builtin_frame_address(0);
    layer_count = 0;
    bool had_memory = svg_with_memory(draw_all);
    svg_forget();
    if (!work.has_picture) {
        sink->lacks_memory |= !had_memory;
        return sink->lacks_memory ? "There is not enough memory for the picture."
                                  : "The file is broken.";
    }
    struct decoded *picture = &sink->picture;
    size_t count = (size_t)picture->stored_width * (size_t)picture->stored_height;
    uint32_t all = 0xFF000000;
    for (size_t i = 0; i < count; i++)
        all &= sink->pixels[i];
    picture->is_opaque = all >> 24 == 0xFF;
    sink->row = picture->height; /* it is complete */
    return NULL;
}
