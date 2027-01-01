#include "svg.h"

/* Text in SVG files. The fonts only have pictures of the letters in a few sizes, so this makes
 * shapes of them, which can have any size, direction and colour. */

#define MAX_LETTERS 20000
/* So much of the area around a pixel is set at the edge of a letter. Some are very thin. */
#define EDGE      0.42f
#define THIN_EDGE 0.3f

static struct letter {
    uint32_t code;
    const struct svg_style *style;
    const struct page_font *font;
    bool is_start;  /* it has a position of its own, and is not just after the last one */
    bool has_x, has_y;
    float x, y;     /* where that is... */
    float move_x, move_y; /* ...or how far it is moved */
    float width;    /* up to the next one */
} *letters;
static int count, room;

/* Positions in the attributes of an element. Each letter takes the next one. */
struct positions {
    struct positions *outer;
    struct svg_text x, y, move_x, move_y;
};

static struct {
    struct svg_view view;
    float scale;  /* of the text on the picture */
    bool is_even; /* it is the same in all directions, and the text is not turned */
    bool keeps_blanks, ends_with_blank;
} writer;

/* --- Finding the letters ------------------------------------------------------- */

static uint32_t next_character(const char **at, const char *end)
{
    uint32_t code = (uint8_t)*(*at)++;
    int more = code >= 0xF0 ? 3 : code >= 0xE0 ? 2 : code >= 0xC0 ? 1 : 0;
    if (more > 0)
        code &= 0x3Fu >> more;
    for (; more > 0 && *at < end && (**at & 0xC0) == 0x80; more--)
        code = code << 6 | (uint8_t)(*(*at)++ & 0x3F);
    return code;
}

/* Take the next number of a list. Returns whether there was one. */
static bool take(struct svg_text *list, const struct svg_style *style, enum svg_direction direction,
                 float *number)
{
    while (list->length > 0 && (svg_is_blank(list->start[0]) || list->start[0] == ','))
        list->start++, list->length--;
    struct svg_text word = { list->start, 0 };
    while (word.length < list->length && !svg_is_blank(word.start[word.length]) &&
           word.start[word.length] != ',')
        word.length++;
    list->start += word.length;
    list->length -= word.length;
    return word.length > 0 && svg_length(word, style, writer.view, direction, number);
}

/* Whether the pictures of letters can be used as they are. */
static bool is_same_size(const struct page_font *font, const struct svg_style *style)
{
    float scale = style->font_size * writer.scale / (float)font->size;
    return writer.is_even && style->stroke.kind == SVG_PAINT_NONE && font->scale == 1 &&
           scale > 0.9f && scale < 1.12f;
}

static void add_letter(uint32_t code, const struct svg_style *style, struct positions *positions)
{
    if (count >= MAX_LETTERS)
        return;
    if (count == room) {
        int larger = room ? 2 * room : 128;
        letters = svg_grow(letters, (size_t)count * sizeof(*letters),
                           (size_t)larger * sizeof(*letters));
        room = larger;
    }
    struct letter *letter = &letters[count];
    float size = style->font_size * writer.scale;
    *letter = (struct letter){ .code = code, .style = style };
    letter->font = font_get(style->family, style->bold, style->italic,
                            !(size < 1000) ? 1000 : (int)(size + 0.5f));
    if (letter->font && !is_same_size(letter->font, style)) /* shapes are best in the largest one */
        letter->font = font_get(style->family, style->bold, style->italic, 1000);
    if (!letter->font)
        return;
    count++;
    for (struct positions *p = positions; p; p = p->outer) { /* the innermost one is the first */
        float number;
        if (take(&p->x, style, SVG_ACROSS, &number) && !letter->has_x) {
            letter->x = number;
            letter->has_x = true;
        }
        if (take(&p->y, style, SVG_DOWN, &number) && !letter->has_y) {
            letter->y = number;
            letter->has_y = true;
        }
        if (take(&p->move_x, style, SVG_ACROSS, &number) && letter->move_x == 0)
            letter->move_x = number;
        if (take(&p->move_y, style, SVG_DOWN, &number) && letter->move_y == 0)
            letter->move_y = number;
    }
    letter->is_start = letter->has_x || letter->has_y || count == 1;
    const struct glyph_entry *glyph = font_find_glyph(letter->font, code);
    /* Something that we have no picture of still takes room. */
    float width = glyph ? (float)(glyph->advance * letter->font->scale)
                        : (float)letter->font->size * 0.6f;
    letter->width = width * style->font_size / (float)letter->font->size + style->letter_spacing;
}

static void add_text(struct svg_text text, const struct svg_style *style,
                     struct positions *positions)
{
    for (const char *at = text.start, *end = at + text.length; at < end;) {
        bool is_blank = svg_is_blank(*at);
        uint32_t code = next_character(&at, end);
        if (is_blank) {
            if (writer.ends_with_blank && !writer.keeps_blanks)
                continue;
            code = ' ';
        }
        writer.ends_with_blank = is_blank;
        if (code == 0xA0)
            code = ' ';
        const char *other = font_replacement(code);
        if (!other) {
            add_letter(code, style, positions);
            continue;
        }
        for (const char *stop = other + strlen(other); other < stop;)
            add_letter(next_character(&other, stop), style, positions);
    }
}

static void find_letters(const struct svg_node *node, const struct svg_style *style,
                         struct positions *outer, int depth)
{
    struct positions positions = { outer, svg_attribute(node, "x"), svg_attribute(node, "y"),
                                   svg_attribute(node, "dx"), svg_attribute(node, "dy") };
    struct svg_text space = svg_attribute(node, "xml:space");
    bool before = writer.keeps_blanks;
    if (space.length > 0)
        writer.keeps_blanks = svg_text_is(space, "preserve");
    for (const struct svg_node *child = node->first; child; child = child->next) {
        if (child->name.length == 0)
            add_text(child->text, style, &positions);
        if ((child->tag != SVG_TSPAN && child->tag != SVG_A) || depth > 20)
            continue;
        struct svg_style *own = svg_get(sizeof(*own)); /* the letters refer to it */
        *own = svg_style(child, style, writer.view);
        if (!own->is_none)
            find_letters(child, own, &positions, depth + 1);
    }
    writer.keeps_blanks = before;
}

/* --- Shapes of letters ------------------------------------------------------------------ */

/* Where the picture of a letter goes. */
struct place {
    const struct page_font *font;
    const struct glyph_entry *glyph;
    float x, y, across, down; /* the size is that of its pixels */
    bool is_thin;
};

static bool has_pixel(const struct place *place, int x, int y)
{
    const struct glyph_entry *glyph = place->glyph;
    if (x < 0 || y < 0 || x >= glyph->width || y >= glyph->height)
        return false;
    const uint8_t *bits = place->font->file + glyph->bits;
    return bits[y * ((glyph->width + 7) / 8) + x / 8] >> (7 - x % 8) & 1;
}

static void add_corner(struct svg_path *path, const struct place *place, bool is_first, float x,
                       float y)
{
    x = place->x + x * place->across;
    y = place->y + y * place->down;
    if (is_first)
        svg_move_to(path, x, y);
    else
        svg_line_to(path, x, y);
}

/* All pixels as they are, for the size that the picture was made for. */
static void add_pixels(struct svg_path *path, const struct place *place)
{
    for (int y = 0; y < place->glyph->height; y++) {
        for (int x = 0; x < place->glyph->width; x++) {
            int start = x;
            while (has_pixel(place, x, y))
                x++;
            if (x == start)
                continue;
            add_corner(path, place, true, (float)start, (float)y);
            add_corner(path, place, false, (float)x, (float)y);
            add_corner(path, place, false, (float)x, (float)y + 1);
            add_corner(path, place, false, (float)start, (float)y + 1);
            svg_close(path);
        }
    }
}

/* How much of the area around the middle of a pixel is set. */
static float amount_at(const struct place *place, int x, int y)
{
    static const int8_t weights[3] = { 1, 2, 1 };
    int sum = 0;
    for (int i = 0; i < 9; i++) {
        if (has_pixel(place, x + i % 3 - 1, y + i / 3 - 1))
            sum += weights[i % 3] * weights[i / 3];
    }
    return (float)sum / 16;
}

/* Follow the line around all that is more than `edge`, until it is back where it started. This
 * looks at the squares between the middles of four pixels. The line goes in at one side of each and
 * out at another one. `amounts` and `seen` are those of the first square. */
static void add_outline(struct svg_path *path, const struct place *place, const float *amounts,
                        uint8_t *seen, size_t across, int x, int y, int side, float edge)
{
    static const int8_t corners[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    size_t corner_at[4] = { 0, 1, across + 1, across };
    bool is_first = true;
    while (!(*seen >> side & 1)) {
        *seen |= (uint8_t)(1 << side);
        int next = (side + 1) % 4;
        while (amounts[corner_at[(next + 1) % 4]] > edge)
            next = (next + 1) % 4;
        const int8_t *a = corners[next], *b = corners[(next + 1) % 4];
        float one = amounts[corner_at[next]], two = amounts[corner_at[(next + 1) % 4]];
        float part = (edge - one) / (two - one);
        add_corner(path, place, is_first, (float)(x + a[0]) + 0.5f + (float)(b[0] - a[0]) * part,
                   (float)(y + a[1]) + 0.5f + (float)(b[1] - a[1]) * part);
        is_first = false;
        /* To the square on the other side. */
        int right = next == 1 ? 1 : next == 3 ? -1 : 0, down = next == 2 ? 1 : next == 0 ? -1 : 0;
        x += right;
        y += down;
        ptrdiff_t moved = down * (ptrdiff_t)across + right;
        amounts += moved;
        seen += moved;
        side = (next + 2) % 4;
    }
    svg_close(path);
}

/* For other sizes: smooth lines around the letter. */
static void add_smooth(struct svg_path *path, const struct place *place)
{
    size_t across = (size_t)place->glyph->width + 4, down = (size_t)place->glyph->height + 4;
    float edge = place->is_thin ? THIN_EDGE : EDGE;
    float *amounts = svg_grow(NULL, 0, across * down * sizeof(*amounts));
    uint8_t *seen = svg_grow(NULL, 0, across * down); /* a bit for each side of a square */
    for (size_t i = 0; i < across * down; i++)
        amounts[i] = amount_at(place, (int)(i % across) - 2, (int)(i / across) - 2);
    for (size_t y = 0; y + 1 < down; y++) {
        for (size_t x = 0; x + 1 < across; x++) {
            size_t i = y * across + x, corners[5] = { i, i + 1, i + across + 1, i + across, i };
            for (int side = 0; side < 4; side++) {
                if (amounts[corners[side]] <= edge && amounts[corners[side + 1]] > edge &&
                    !(seen[i] >> side & 1))
                    add_outline(path, place, amounts + i, seen + i, across, (int)x - 2, (int)y - 2,
                                side, edge);
            }
        }
    }
    svg_free(amounts);
    svg_free(seen);
}

static void add_shape(struct svg_path *path, const struct letter *letter, float x, float y,
                      struct svg_matrix matrix, float stretch)
{
    const struct page_font *font = letter->font;
    struct place place = { .font = font, .glyph = font_find_glyph(font, letter->code),
                           .is_thin = letter->style->family == FAMILY_MONO &&
                                      !letter->style->bold };
    if (!place.glyph || place.glyph->width == 0)
        return;
    float size = letter->style->font_size / (float)font->size * (float)font->scale;
    place.across = size * stretch;
    place.down = size;
    bool is_same = is_same_size(font, letter->style);
    if (is_same) { /* use the pixels of the picture */
        place.across = 1 / matrix.a;
        place.down = 1 / matrix.d;
        x = (floorf(x * matrix.a + matrix.e + 0.5f) - matrix.e) / matrix.a;
        y = (floorf(y * matrix.d + matrix.f + 0.5f) - matrix.f) / matrix.d;
    }
    place.x = x + (float)place.glyph->x * place.across;
    place.y = y - (float)place.glyph->top * place.down;
    if (is_same)
        add_pixels(path, &place);
    else
        add_smooth(path, &place);
}

/* --- Putting it together -------------------------------------------------------------------- */

static float baseline_of(const struct letter *letter)
{
    float size = letter->style->font_size, part = size / (float)letter->font->size;
    switch (letter->style->baseline) {
    case SVG_BASELINE_MIDDLE:
        return size * 0.35f;
    case SVG_BASELINE_TOP:
        return (float)letter->font->ascent * part;
    case SVG_BASELINE_BOTTOM:
        return -(float)letter->font->descent * part;
    default:
        return 0;
    }
}

/* Find out how wide the letters up to the next one with its own position are. */
static float measure(int from, int *end)
{
    float width = 0;
    int i = from;
    do {
        width += letters[i].width + (i > from ? letters[i].move_x : 0);
        i++;
    } while (i < count && !letters[i].is_start);
    *end = i;
    return width - letters[i - 1].style->letter_spacing;
}

void svg_write(const struct svg_node *node, const struct svg_style *style, struct svg_view view,
               struct svg_matrix matrix, svg_draw_letters *draw)
{
    letters = NULL;
    count = room = 0;
    writer.view = view;
    writer.scale = svg_scale(matrix);
    writer.is_even = matrix.b == 0 && matrix.c == 0 && matrix.a > 0 &&
                     fabsf(matrix.a - matrix.d) < 0.02f * matrix.a &&
                     svg_attribute(node, "lengthadjust").length == 0;
    writer.keeps_blanks = false;
    writer.ends_with_blank = true;
    find_letters(node, style, NULL, 0);
    while (count > 0 && letters[count - 1].code == ' ' && !writer.keeps_blanks)
        count--;

    float x = 0, y = 0, stretch = 1, spacing = 0, wanted;
    struct svg_path path = { 0 };
    int end;
    if (count > 0 && svg_length(svg_attribute(node, "textlength"), style, view, SVG_ACROSS,
                                &wanted) && wanted > 0) {
        float width = measure(0, &end);
        if (end == count && width > 0) { /* it has to be exactly this wide */
            if (svg_text_is(svg_attribute(node, "lengthadjust"), "spacingandglyphs"))
                stretch = wanted / width;
            else if (count > 1)
                spacing = (wanted - width) / (float)(count - 1);
        }
    }
    for (int start = 0; start < count; start = end) {
        float width = measure(start, &end) * stretch + spacing * (float)(end - start - 1);
        x = letters[start].has_x ? letters[start].x : x;
        y = letters[start].has_y ? letters[start].y : y;
        enum svg_anchor anchor = letters[start].style->anchor;
        x -= anchor == SVG_ANCHOR_MIDDLE ? width / 2 : anchor == SVG_ANCHOR_END ? width : 0;
        for (int i = start; i < end; i++) {
            const struct letter *letter = &letters[i];
            x += letter->move_x;
            y += letter->move_y;
            add_shape(&path, letter, x, y + baseline_of(letter), matrix, stretch);
            x += letter->width * stretch + spacing;
            if (i + 1 == count || letters[i + 1].style != letter->style) {
                struct letter *all = letters; /* drawing can write other texts */
                int all_count = count, all_room = room;
                if (path.count > 0 && !letter->style->is_hidden)
                    draw(&path, letter->style, matrix);
                letters = all;
                count = all_count;
                room = all_room;
                svg_path_clear(&path, 1);
            }
        }
    }
    svg_free(path.points);
    svg_free(path.corners);
    svg_free(path.parts);
    svg_free(letters);
    letters = NULL;
}
