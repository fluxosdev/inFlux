#include "svg.h"

/* What the elements of an SVG file look like. */

/* --- Matrices ------------------------------------------------------------------ */

struct svg_matrix svg_multiply(struct svg_matrix o, struct svg_matrix i)
{
    return (struct svg_matrix){
        o.a * i.a + o.c * i.b, o.b * i.a + o.d * i.b, o.a * i.c + o.c * i.d,
        o.b * i.c + o.d * i.d, o.a * i.e + o.c * i.f + o.e, o.b * i.e + o.d * i.f + o.f,
    };
}

bool svg_invert(struct svg_matrix m, struct svg_matrix *result)
{
    double size = (double)m.a * m.d - (double)m.b * m.c;
    if (!(fabs(size) > 1e-12) || !isfinite(size))
        return false;
    *result = (struct svg_matrix){
        (float)(m.d / size), (float)(-m.b / size), (float)(-m.c / size), (float)(m.a / size),
        (float)(((double)m.c * m.f - (double)m.d * m.e) / size),
        (float)(((double)m.b * m.e - (double)m.a * m.f) / size),
    };
    return true;
}

float svg_scale(struct svg_matrix matrix)
{
    float size = fabsf(matrix.a * matrix.d - matrix.b * matrix.c);
    return isfinite(size) ? sqrtf(size) : 0;
}

/* Read a function such as "rotate" with its numbers, whose units do not matter here. */
static struct svg_matrix read_function(struct svg_text name, struct svg_text inside)
{
    float n[6] = { 0 };
    int count = 0;
    while (count < 6 && svg_number(&inside, &n[count])) {
        bool is_turn = svg_starts_with(inside, "turn"), is_radian = svg_starts_with(inside, "rad");
        n[count] *= is_turn ? 360 : is_radian ? (float)(180 / M_PI) : 1;
        while (inside.length > 0 && ((svg_lower(inside.start[0]) >= 'a' &&
                                      svg_lower(inside.start[0]) <= 'z') ||
                                     inside.start[0] == '%'))
            inside.start++, inside.length--;
        count++;
    }
    float angle = n[0] * (float)(M_PI / 180);
    if (svg_text_is(name, "matrix") && count == 6)
        return (struct svg_matrix){ n[0], n[1], n[2], n[3], n[4], n[5] };
    if (svg_text_is(name, "translate"))
        return (struct svg_matrix){ 1, 0, 0, 1, n[0], n[1] };
    if (svg_text_is(name, "translatex"))
        return (struct svg_matrix){ 1, 0, 0, 1, n[0], 0 };
    if (svg_text_is(name, "translatey"))
        return (struct svg_matrix){ 1, 0, 0, 1, 0, n[0] };
    if (svg_text_is(name, "scale") && count > 0)
        return (struct svg_matrix){ n[0], 0, 0, count > 1 ? n[1] : n[0], 0, 0 };
    if (svg_text_is(name, "scalex") && count > 0)
        return (struct svg_matrix){ n[0], 0, 0, 1, 0, 0 };
    if (svg_text_is(name, "scaley") && count > 0)
        return (struct svg_matrix){ 1, 0, 0, n[0], 0, 0 };
    if (svg_text_is(name, "rotate")) { /* around a point */
        float sine = sinf(angle), cosine = cosf(angle), x = n[1], y = n[2];
        return (struct svg_matrix){ cosine, sine, -sine, cosine, x - cosine * x + sine * y,
                                    y - sine * x - cosine * y };
    }
    if (svg_text_is(name, "skewx"))
        return (struct svg_matrix){ 1, 0, tanf(angle), 1, 0, 0 };
    if (svg_text_is(name, "skewy"))
        return (struct svg_matrix){ 1, tanf(angle), 0, 1, 0, 0 };
    return SVG_IDENTITY;
}

struct svg_matrix svg_transform(struct svg_text text)
{
    struct svg_matrix matrix = SVG_IDENTITY;
    while (text.length > 0) {
        struct svg_text name = svg_until(&text, '('), inside = svg_until(&text, ')');
        name = svg_trim(name);
        while (name.length > 0 && (name.start[0] == ',' || svg_is_blank(name.start[0])))
            name.start++, name.length--;
        if (name.length > 0)
            matrix = svg_multiply(matrix, read_function(name, inside));
    }
    return matrix;
}

/* --- Values ---------------------------------------------------------------------- */

bool svg_length(struct svg_text text, const struct svg_style *style, struct svg_view view,
                enum svg_direction direction, float *length)
{
    static const struct {
        const char *name;
        float pixels;
    } units[] = { { "px", 1 }, { "pt", 4.0f / 3 }, { "pc", 16 }, { "mm", 96 / 25.4f },
                  { "cm", 96 / 2.54f }, { "in", 96 }, { "rem", 16 } };
    float number;
    if (!svg_number(&text, &number))
        return false;
    text = svg_trim(text);
    if (text.length > 0 && text.start[0] == '%') {
        float whole = direction == SVG_ACROSS ? view.width : view.height;
        if (direction == SVG_DIAGONAL)
            whole = sqrtf((view.width * view.width + view.height * view.height) / 2);
        number *= whole / 100;
    } else if (svg_text_is(text, "em")) {
        number *= style->font_size;
    } else if (svg_text_is(text, "ex") || svg_text_is(text, "ch")) {
        number *= style->font_size / 2;
    }
    for (size_t i = 0; i < sizeof(units) / sizeof(units[0]); i++) {
        if (svg_text_is(text, units[i].name))
            number *= units[i].pixels;
    }
    *length = number;
    return true;
}

float svg_size(const struct svg_node *node, const char *name, const struct svg_style *style,
               struct svg_view view, enum svg_direction direction, float other)
{
    svg_length(svg_attribute(node, name), style, view, direction, &other);
    return other;
}

float svg_fraction(struct svg_text text, float other)
{
    float number;
    if (!svg_number(&text, &number))
        return other;
    return text.length > 0 && text.start[0] == '%' ? number / 100 : number;
}

static float limit(float number, float least, float most)
{
    return number < least ? least : number > most ? most : number;
}

static int hex_value(char c)
{
    c = svg_lower(c);
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static uint32_t colour_part(float number)
{
    return (uint32_t)(limit(number, 0, 255) + 0.5f);
}

/* One of the three colours for a hue in degrees, which is shifted for that. */
static float hue_part(float hue, float saturation, float lightness)
{
    hue = fmodf(hue, 360);
    hue += hue < 0 ? 360 : 0;
    float most = saturation * (lightness < 0.5f ? lightness : 1 - lightness);
    float high = lightness + most, low = lightness - most;
    return 255 * (hue < 60 ? low + (high - low) * hue / 60 : hue < 180 ? high
                : hue < 240 ? low + (high - low) * (240 - hue) / 60 : low);
}

/* Read a colour. Returns false if it is none. */
static bool read_colour(struct svg_text text, uint32_t current, uint32_t *colour)
{
    text = svg_trim(text);
    if (text.length > 0 && text.start[0] == '#') {
        uint32_t digits = 0;
        bool is_short = text.length == 4 || text.length == 5;
        if (!is_short && text.length != 7 && text.length != 9)
            return false;
        for (size_t i = 1; i < text.length; i++) {
            int digit = hex_value(text.start[i]);
            if (digit < 0)
                return false;
            digits = digits << 4 | (uint32_t)digit;
            if (is_short) /* each digit stands for two */
                digits = digits << 4 | (uint32_t)digit;
        }
        *colour = text.length == 5 || text.length == 9 ? digits >> 8 | digits << 24
                                                       : 0xFF000000 | digits;
        return true;
    }
    if (svg_text_is(text, "currentcolor") || svg_text_is(text, "transparent")) {
        *colour = svg_text_is(text, "transparent") ? 0 : current;
        return true;
    }
    bool is_rgb = svg_starts_with(text, "rgb"), is_hsl = svg_starts_with(text, "hsl");
    if (!is_rgb && !is_hsl)
        return colour_named(text.start, text.length, colour);
    svg_until(&text, '(');
    float parts[4] = { 0, 0, 0, 1 };
    for (int i = 0; i < 4; i++) {
        if (i == 3) { /* there can be a slash */
            text = svg_trim(text);
            if (text.length > 0 && text.start[0] == '/')
                text.start++, text.length--;
        }
        if (!svg_number(&text, &parts[i])) {
            if (i < 3)
                return false;
            break;
        }
        if (text.length > 0 && text.start[0] == '%') {
            text.start++, text.length--;
            parts[i] *= is_rgb && i < 3 ? 2.55f : 0.01f;
        }
    }
    uint32_t opacity = colour_part(parts[3] * 255);
    if (is_hsl) {
        float hue = parts[0], saturation = limit(parts[1], 0, 1), light = limit(parts[2], 0, 1);
        for (int i = 0; i < 3; i++)
            parts[i] = hue_part(hue + 120 - 120 * (float)i, saturation, light);
    }
    *colour = opacity << 24 | colour_part(parts[0]) << 16 | colour_part(parts[1]) << 8 |
              colour_part(parts[2]);
    return true;
}

/* What something is filled with: a colour, or another element and what to take instead of it. */
static void read_paint(struct svg_paint *paint, struct svg_text text, uint32_t current)
{
    text = svg_trim(text);
    struct svg_paint result = { .kind = SVG_PAINT_COLOUR };
    if (svg_text_is(text, "none")) {
        result.kind = SVG_PAINT_NONE;
    } else if (svg_starts_with(text, "url(")) {
        result.node = svg_follow(text);
        result.kind = SVG_PAINT_NODE;
        svg_until(&text, ')');
        read_colour(text, current, &result.colour);
    } else if (!read_colour(text, current, &result.colour)) {
        return;
    }
    *paint = result;
}

/* --- Properties -------------------------------------------------------------------- */

enum property {
    P_BASELINE, P_BASELINE_2, P_BLEND, P_CLIP_PATH, P_CLIP_RULE, P_COLOUR, P_DISPLAY, P_FILL,
    P_FILL_OPACITY, P_FILL_RULE, P_FILTER, P_FILTER_COLOURS, P_FLOOD_COLOUR, P_FLOOD_OPACITY,
    P_FONT, P_FONT_FAMILY, P_FONT_SIZE, P_FONT_STYLE, P_FONT_WEIGHT, P_LETTER_SPACING,
    P_MARKER, P_MARKER_END, P_MARKER_MIDDLE, P_MARKER_START, P_MASK, P_OPACITY, P_PAINT_ORDER,
    P_STOP_COLOUR, P_STOP_OPACITY, P_STROKE, P_STROKE_CAP, P_STROKE_DASHES,
    P_STROKE_JOIN, P_STROKE_MITER, P_STROKE_OFFSET, P_STROKE_OPACITY, P_STROKE_WIDTH,
    P_TEXT_ANCHOR, P_TRANSFORM, P_VISIBILITY,
    P_COUNT,
};

static const char *const property_names[P_COUNT] = {
    "alignment-baseline", "dominant-baseline", "mix-blend-mode", "clip-path", "clip-rule",
    "color", "display", "fill", "fill-opacity", "fill-rule", "filter",
    "color-interpolation-filters", "flood-color", "flood-opacity", "font",
    "font-family", "font-size", "font-style",
    "font-weight", "letter-spacing", "marker", "marker-end", "marker-mid", "marker-start", "mask",
    "opacity", "paint-order", "stop-color", "stop-opacity", "stroke", "stroke-linecap",
    "stroke-dasharray", "stroke-linejoin", "stroke-miterlimit", "stroke-dashoffset",
    "stroke-opacity", "stroke-width", "text-anchor", "transform", "visibility",
};

/* The values that an element has in the end, which are empty if there are none. */
typedef struct svg_text value_list[P_COUNT];

static void set_value(value_list values, struct svg_text name, struct svg_text value)
{
    while (svg_starts_with(value, "var(")) { /* only what is to be taken if it is not there */
        svg_until(&value, ',');
        value = svg_trim(value);
        value.length -= value.length > 0;
    }
    for (int i = 0; i < P_COUNT; i++) {
        if (svg_text_is(name, property_names[i]))
            values[i] = value;
    }
}

/* Read declarations such as "fill: red; stroke: none". */
static void set_declarations(value_list values, struct svg_text text, bool important)
{
    static const char mark[] = "!important";
    while (text.length > 0) {
        size_t end = 0;
        int depth = 0; /* an address can have a semicolon */
        for (; end < text.length && (text.start[end] != ';' || depth > 0); end++)
            depth += text.start[end] == '(' ? 1 : text.start[end] == ')' ? -1 : 0;
        struct svg_text value = { text.start, end };
        size_t skipped = end < text.length ? end + 1 : end;
        text.start += skipped;
        text.length -= skipped;
        struct svg_text name = svg_trim(svg_until(&value, ':'));
        value = svg_trim(value);
        bool is_important = value.length > strlen(mark) &&
                            svg_text_is((struct svg_text){ value.start + value.length -
                                                           strlen(mark), strlen(mark) }, mark);
        if (is_important)
            value = svg_trim((struct svg_text){ value.start, value.length - strlen(mark) });
        if (is_important == important && value.length > 0)
            set_value(values, name, value);
    }
}

/* --- Style sheets --------------------------------------------------------------------- */

/* A selector is kept as its text, which starts with its last part that has not been looked at. */
static struct rule {
    struct rule *next;
    struct svg_text selector, declarations;
    int weight;
} *rules;

static bool is_name(char c)
{
    return (svg_lower(c) >= 'a' && svg_lower(c) <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
           c == '_' || (c & 0x80);
}

/* How important a selector is: its ids, then its classes, and then its names. */
static int find_weight(struct svg_text selector)
{
    int weight = 0;
    for (size_t i = 0; i < selector.length; i++) {
        char c = selector.start[i], before = i > 0 ? selector.start[i - 1] : ' ';
        if (c == '#')
            weight += 0x10000;
        else if (c == '.' || c == '[' || c == ':')
            weight += 0x100;
        else if (is_name(c) && !is_name(before) && before != '#' && before != '.' &&
                 before != ':')
            weight++;
    }
    return weight;
}

static void add_rule(struct svg_text selector, struct svg_text declarations)
{
    struct rule *rule = svg_get(sizeof(*rule));
    rule->selector = selector;
    rule->declarations = declarations;
    rule->weight = find_weight(selector);
    struct rule **place = &rules;
    while (*place && (*place)->weight <= rule->weight) /* the strongest one is the last */
        place = &(*place)->next;
    rule->next = *place;
    *place = rule;
}

/* Cut off what is between brackets, and what is before them. */
static struct svg_text read_block(struct svg_text *text, struct svg_text *before)
{
    *before = svg_trim(svg_until(text, '{'));
    size_t end = 0;
    for (int depth = 1; end < text->length; end++) {
        depth += text->start[end] == '{' ? 1 : text->start[end] == '}' ? -1 : 0;
        if (depth == 0)
            break;
    }
    struct svg_text inside = { text->start, end };
    end += end < text->length;
    text->start += end;
    text->length -= end;
    return inside;
}

static bool has_word(struct svg_text text, const char *word)
{
    for (; text.length > 0; text.start++, text.length--) {
        if (svg_starts_with(text, word))
            return true;
    }
    return false;
}

static void read_sheet(struct svg_text text, int depth)
{
    while (text.length > 0) {
        struct svg_text before, inside = read_block(&text, &before);
        while (svg_starts_with(before, "@import") || svg_starts_with(before, "@charset") ||
               svg_starts_with(before, "@namespace")) {
            svg_until(&before, ';');
            before = svg_trim(before);
        }
        if (svg_starts_with(before, "@media")) {
            bool is_other = has_word(before, "print") || has_word(before, "dark") ||
                            has_word(before, "reduce");
            if (!is_other && depth < 4)
                read_sheet(inside, depth + 1);
            continue;
        }
        while (before.length > 0 && before.start[0] != '@')
            add_rule(svg_trim(svg_until(&before, ',')), inside);
    }
}

/* All of the text in an element, without comments. */
static struct svg_text sheet_text(const struct svg_node *node)
{
    size_t length = 0;
    for (const struct svg_node *child = node->first; child; child = child->next)
        length += child->text.length;
    char *text = svg_get(length + 1);
    length = 0;
    for (const struct svg_node *child = node->first; child; child = child->next) {
        memcpy(text + length, child->text.start, child->text.length);
        length += child->text.length;
    }
    for (size_t i = 0; i + 1 < length; i++) {
        if (text[i] != '/' || text[i + 1] != '*')
            continue;
        size_t end = i + 2;
        while (end + 1 < length && (text[end] != '*' || text[end + 1] != '/'))
            end++;
        end = end + 2 < length ? end + 2 : length;
        memset(text + i, ' ', end - i);
    }
    return (struct svg_text){ text, length };
}

void svg_read_sheets(struct svg_node *root)
{
    rules = NULL;
    for (struct svg_node *node = root; node;) {
        if (node->tag == SVG_STYLE)
            read_sheet(sheet_text(node), 0);
        if (node->first) {
            node = node->first;
            continue;
        }
        while (node != root && !node->next)
            node = node->parent;
        node = node == root ? NULL : node->next;
    }
}

static bool has_class(const struct svg_node *node, struct svg_text name)
{
    struct svg_text all = svg_attribute(node, "class");
    while (all.length > 0) {
        size_t length = 0;
        while (length < all.length && !svg_is_blank(all.start[length]))
            length++;
        if (length == name.length && memcmp(all.start, name.start, length) == 0)
            return true;
        length += length < all.length;
        all.start += length;
        all.length -= length;
    }
    return false;
}

/* Whether an element has what is between square brackets, such as "width" or "class='big'". */
static bool attribute_matches(const struct svg_node *node, struct svg_text condition)
{
    struct svg_text name = { condition.start, 0 };
    while (name.length < condition.length && is_name(name.start[name.length]))
        name.length++;
    struct svg_text wanted = { name.start + name.length, condition.length - name.length };
    char kind = wanted.length > 0 ? wanted.start[0] : 0; /* also for ^=, $=, *= and so on */
    svg_until(&wanted, '=');
    wanted = svg_trim(wanted);
    if (wanted.length >= 2 && (wanted.start[0] == '"' || wanted.start[0] == '\''))
        wanted = (struct svg_text){ wanted.start + 1, wanted.length - 2 };
    for (const struct svg_attribute *a = node->attributes; a; a = a->next) {
        struct svg_text value = a->value;
        bool is_same = a->name.length == name.length;
        for (size_t i = 0; i < name.length && is_same; i++)
            is_same = svg_lower(name.start[i]) == a->name.start[i];
        if (!is_same)
            continue;
        if (!kind)
            return true;
        if (wanted.length > value.length || (kind == '=' && wanted.length != value.length))
            return false;
        size_t last = value.length - wanted.length;
        size_t from = kind == '$' ? last : 0, to = kind == '*' || kind == '~' ? last : from;
        for (size_t i = from; i <= to; i++) {
            if (memcmp(value.start + i, wanted.start, wanted.length) == 0)
                return true;
        }
        return false;
    }
    return false;
}

/* Whether there is no other element before, or after it. */
static bool is_at_end(const struct svg_node *node, bool is_first)
{
    do
        node = is_first ? node->previous : node->next;
    while (node && node->name.length == 0);
    return !node;
}

/* Whether an element has all of a part such as "path.big". Returns false for what is unknown. */
static bool part_matches(const struct svg_node *node, struct svg_text part)
{
    while (part.length > 0) {
        char kind = part.start[0];
        if (kind == '*') {
            part.start++, part.length--;
            continue;
        }
        if (kind == '[') {
            part.start++, part.length--;
            if (!attribute_matches(node, svg_until(&part, ']')))
                return false;
            continue;
        }
        size_t start = is_name(kind) ? 0 : 1, end = start;
        while (end < part.length && is_name(part.start[end]))
            end++;
        struct svg_text name = { part.start + start, end - start };
        if (name.length == 0)
            return false;
        if (kind == '.') {
            if (!has_class(node, name))
                return false;
        } else if (kind == '#') {
            if (node->id.length != name.length ||
                memcmp(node->id.start, name.start, name.length) != 0)
                return false;
        } else if (kind == ':') {
            bool is_first = svg_text_is(name, "first-child");
            if (is_first || svg_text_is(name, "last-child")) {
                if (!is_at_end(node, is_first))
                    return false;
            } else if (!svg_text_is(name, "root") || node->parent->parent) {
                return false;
            }
        } else if (start == 1 || node->name.length != name.length) {
            return false;
        } else {
            for (size_t i = 0; i < name.length; i++) {
                if (svg_lower(name.start[i]) != node->name.start[i])
                    return false;
            }
        }
        part.start += end;
        part.length -= end;
    }
    return true;
}

static bool selector_matches(const struct svg_node *node, struct svg_text selector, int depth)
{
    selector = svg_trim(selector);
    size_t start = selector.length;
    while (start > 0 && !svg_is_blank(selector.start[start - 1]) &&
           selector.start[start - 1] != '>')
        start--;
    struct svg_text last = { selector.start + start, selector.length - start };
    struct svg_text rest = svg_trim((struct svg_text){ selector.start, start });
    if (last.length == 0 || !part_matches(node, last))
        return false;
    if (rest.length == 0)
        return true;
    bool is_child = rest.start[rest.length - 1] == '>';
    rest.length -= is_child;
    for (node = node->parent; node && node->parent && depth < 8; node = node->parent) {
        if (selector_matches(node, rest, depth + 1))
            return true;
        if (is_child)
            return false;
    }
    return false;
}

/* --- Putting it together ------------------------------------------------------------------ */

struct svg_style svg_first_style(void)
{
    return (struct svg_style){
        .colour = 0xFF000000, .fill = { .kind = SVG_PAINT_COLOUR, .colour = 0xFF000000 },
        .fill_opacity = 1, .stroke_opacity = 1, .stroke_width = 1, .miter_limit = 4,
        .font_size = 16, .family = FAMILY_SERIF, .opacity = 1, .stop_colour = 0xFF000000,
        .stop_opacity = 1, .filters_light = true, .flood_colour = 0xFF000000, .flood_opacity = 1,
    };
}

static void read_font_size(struct svg_style *style, const struct svg_style *parent,
                           struct svg_text text)
{
    static const struct {
        const char *name;
        float size;
    } sizes[] = { { "xx-small", 9 }, { "x-small", 10 }, { "small", 13 }, { "medium", 16 },
                  { "large", 18 }, { "x-large", 24 }, { "xx-large", 32 } };
    float size;
    /* A percentage is one of the font around it. */
    struct svg_view view = { parent->font_size, parent->font_size };
    if (svg_length(text, parent, view, SVG_ACROSS, &size) && size >= 0)
        style->font_size = size;
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        if (svg_text_is(text, sizes[i].name))
            style->font_size = sizes[i].size;
    }
    if (svg_text_is(text, "larger") || svg_text_is(text, "smaller"))
        style->font_size = parent->font_size * (svg_text_is(text, "larger") ? 1.2f : 1 / 1.2f);
}

static void read_family(struct svg_style *style, struct svg_text text)
{
    static const struct {
        const char *word;
        enum family family;
    } words[] = {
        { "mono", FAMILY_MONO }, { "courier", FAMILY_MONO }, { "consol", FAMILY_MONO },
        { "menlo", FAMILY_MONO }, { "sans", FAMILY_SANS }, { "arial", FAMILY_SANS },
        { "helvetica", FAMILY_SANS }, { "verdana", FAMILY_SANS }, { "tahoma", FAMILY_SANS },
        { "roboto", FAMILY_SANS }, { "segoe", FAMILY_SANS }, { "calibri", FAMILY_SANS },
        { "inter", FAMILY_SANS }, { "system", FAMILY_SANS }, { "ui-", FAMILY_SANS },
        { "lucida", FAMILY_SANS }, { "geneva", FAMILY_SANS }, { "trebuchet", FAMILY_SANS },
        { "times", FAMILY_SERIF },
        { "serif", FAMILY_SERIF }, { "georgia", FAMILY_SERIF }, { "garamond", FAMILY_SERIF },
    };
    while (text.length > 0) { /* the first one that we know something about */
        struct svg_text name = svg_until(&text, ',');
        for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
            if (has_word(name, words[i].word)) {
                style->family = words[i].family;
                return;
            }
        }
    }
    style->family = FAMILY_SERIF;
}

static void read_weight(struct svg_style *style, struct svg_text text)
{
    float number;
    if (svg_starts_with(text, "bold"))
        style->bold = true;
    else if (svg_text_is(text, "normal") || svg_text_is(text, "lighter"))
        style->bold = false;
    else if (svg_number(&text, &number))
        style->bold = number >= 600;
}

/* Such as "italic bold 12px/30px Georgia, serif". */
static void read_font(struct svg_style *style, const struct svg_style *parent,
                      struct svg_text text)
{
    style->bold = has_word(text, "bold");
    style->italic = has_word(text, "italic") || has_word(text, "oblique");
    while (text.length > 0) {
        struct svg_text word = svg_until(&text, ' ');
        word = svg_until(&word, '/');
        if (word.length > 2 && word.start[0] >= '0' && word.start[0] <= '9' &&
            (word.start[word.length - 1] < '0' || word.start[word.length - 1] > '9')) {
            read_font_size(style, parent, word);
            read_family(style, text);
            return;
        }
    }
}

static bool read_word(struct svg_text text, const char *const *words, int *index)
{
    for (int i = 0; words[i]; i++) {
        if (svg_text_is(text, words[i])) {
            *index = i;
            return true;
        }
    }
    return false;
}

static void apply(struct svg_style *style, const struct svg_style *parent, enum property property,
                  struct svg_text text, struct svg_view view)
{
    static const char *const caps[] = { "butt", "round", "square", NULL };
    static const char *const joins[] = { "miter", "round", "bevel", NULL };
    static const char *const anchors[] = { "start", "middle", "end", NULL };
    static const char *const middles[] = { "middle", "central", NULL };
    static const char *const tops[] = { "hanging", "text-before-edge", "text-top", "top", NULL };
    static const char *const bottoms[] = { "text-after-edge", "text-bottom", "ideographic",
                                           "bottom", NULL };
    int index = 0;
    float number;
    if (svg_text_is(text, "inherit")) {
        /* Most are inherited anyway. */
        if (property == P_OPACITY)
            style->opacity = parent->opacity;
        else if (property == P_STOP_COLOUR)
            style->stop_colour = parent->stop_colour;
        else if (property == P_STOP_OPACITY)
            style->stop_opacity = parent->stop_opacity;
        else if (property == P_DISPLAY)
            style->is_none = parent->is_none;
        return;
    }
    switch (property) {
    case P_BASELINE:
    case P_BASELINE_2:
        style->baseline = read_word(text, middles, &index) ? SVG_BASELINE_MIDDLE
                        : read_word(text, tops, &index) ? SVG_BASELINE_TOP
                        : read_word(text, bottoms, &index) ? SVG_BASELINE_BOTTOM
                                                           : SVG_BASELINE_NORMAL;
        break;
    case P_BLEND:
        style->blend = svg_blend_mode(text);
        break;
    case P_CLIP_PATH:
        style->clip_path = text;
        break;
    case P_CLIP_RULE:
        style->clip_even_odd = svg_text_is(text, "evenodd");
        break;
    case P_COLOUR: /* see below */
        break;
    case P_DISPLAY:
        style->is_none = svg_text_is(text, "none");
        break;
    case P_FILL:
        read_paint(&style->fill, text, style->colour);
        break;
    case P_FILL_OPACITY:
        style->fill_opacity = limit(svg_fraction(text, 1), 0, 1);
        break;
    case P_FILL_RULE:
        style->fill_even_odd = svg_text_is(text, "evenodd");
        break;
    case P_FILTER:
        style->filter = text;
        break;
    case P_FILTER_COLOURS:
        style->filters_light = !svg_text_is(text, "srgb");
        break;
    case P_FLOOD_COLOUR:
        read_colour(text, style->colour, &style->flood_colour);
        break;
    case P_FLOOD_OPACITY:
        style->flood_opacity = limit(svg_fraction(text, 1), 0, 1);
        break;
    case P_FONT:
        read_font(style, parent, text);
        break;
    case P_FONT_FAMILY:
        read_family(style, text);
        break;
    case P_FONT_SIZE:
        read_font_size(style, parent, text);
        break;
    case P_FONT_STYLE:
        style->italic = svg_text_is(text, "italic") || svg_starts_with(text, "oblique");
        break;
    case P_FONT_WEIGHT:
        read_weight(style, text);
        break;
    case P_LETTER_SPACING:
        if (!svg_length(text, style, view, SVG_ACROSS, &style->letter_spacing))
            style->letter_spacing = 0;
        break;
    case P_MARKER:
        style->marker_start = style->marker_middle = style->marker_end = text;
        break;
    case P_MARKER_END:
        style->marker_end = text;
        break;
    case P_MARKER_MIDDLE:
        style->marker_middle = text;
        break;
    case P_MARKER_START:
        style->marker_start = text;
        break;
    case P_MASK:
        style->mask = text;
        break;
    case P_OPACITY:
        style->opacity = limit(svg_fraction(text, 1), 0, 1);
        break;
    case P_PAINT_ORDER:
        style->stroke_first = svg_starts_with(text, "stroke") || svg_starts_with(text, "markers s");
        break;
    case P_STOP_COLOUR:
        read_colour(text, style->colour, &style->stop_colour);
        break;
    case P_STOP_OPACITY:
        style->stop_opacity = limit(svg_fraction(text, 1), 0, 1);
        break;
    case P_STROKE:
        read_paint(&style->stroke, text, style->colour);
        break;
    case P_STROKE_CAP:
        if (read_word(text, caps, &index))
            style->cap = (enum svg_cap)index;
        break;
    case P_STROKE_DASHES:
        style->dashes = svg_text_is(text, "none") ? (struct svg_text){ "", 0 } : text;
        break;
    case P_STROKE_JOIN:
        if (read_word(text, joins, &index))
            style->join = (enum svg_join)index;
        else if (svg_starts_with(text, "miter"))
            style->join = SVG_JOIN_MITER;
        break;
    case P_STROKE_MITER:
        if (svg_number(&text, &number) && number >= 1)
            style->miter_limit = number;
        break;
    case P_STROKE_OFFSET:
        svg_length(text, style, view, SVG_DIAGONAL, &style->dash_offset);
        break;
    case P_STROKE_OPACITY:
        style->stroke_opacity = limit(svg_fraction(text, 1), 0, 1);
        break;
    case P_STROKE_WIDTH:
        if (svg_length(text, style, view, SVG_DIAGONAL, &number) && number >= 0)
            style->stroke_width = number;
        break;
    case P_TEXT_ANCHOR:
        if (read_word(text, anchors, &index))
            style->anchor = (enum svg_anchor)index;
        break;
    case P_TRANSFORM:
        style->transform = text;
        break;
    case P_VISIBILITY:
        style->is_hidden = !svg_text_is(text, "visible");
        break;
    case P_COUNT:
        break;
    }
}

struct svg_style svg_style(const struct svg_node *node, const struct svg_style *parent,
                           struct svg_view view)
{
    static const enum property first[] = { P_FONT, P_FONT_SIZE, P_COLOUR };
    static value_list values; /* there is not much room on the stack */
    memset(values, 0, sizeof(values));
    for (const struct svg_attribute *a = node->attributes; a; a = a->next) {
        if (a->value.length > 0)
            set_value(values, a->name, svg_trim(a->value));
    }
    struct svg_text own = svg_attribute(node, "style");
    for (int important = 0; important < 2; important++) {
        for (const struct rule *rule = rules; rule; rule = rule->next) {
            if (selector_matches(node, rule->selector, 0))
                set_declarations(values, rule->declarations, important);
        }
        set_declarations(values, own, important);
    }

    struct svg_style style = *parent;
    style.is_none = false;
    style.opacity = style.stop_opacity = style.flood_opacity = 1;
    style.stop_colour = style.flood_colour = 0xFF000000;
    style.blend = 0;
    style.clip_path = style.mask = style.filter = style.transform = (struct svg_text){ "", 0 };
    if (values[P_COLOUR].length > 0)
        read_colour(values[P_COLOUR], parent->colour, &style.colour);
    for (size_t i = 0; i < sizeof(first) / sizeof(first[0]); i++) { /* others depend on these */
        if (values[first[i]].length > 0)
            apply(&style, parent, first[i], values[first[i]], view);
        values[first[i]].length = 0;
    }
    for (int i = 0; i < P_COUNT; i++) {
        if (values[i].length > 0)
            apply(&style, parent, (enum property)i, values[i], view);
    }
    return style;
}
