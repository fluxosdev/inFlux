#include "browser.h"
#include "lib/unicode.h"

/*
 * The fonts for pages. The files are described in /usr/share/fonts/README. Each has one kind of
 * letters in several sizes, and is only read when it is needed for the first time.
 */

#define DIRECTORY  "/usr/share/fonts"
#define MAX_SIZES  16
#define MAX_FILE   0x100000

struct font_header {
    char magic[8];
    uint32_t size_count;
};

struct size_entry {
    uint16_t size;
    uint8_t ascent, descent;
    uint32_t count; /* of the glyphs */
    uint32_t glyphs; /* where they are in the file */
};

struct glyph_entry {
    uint32_t bits; /* where they are in the file */
    uint16_t code;
    int8_t x, top; /* where the picture starts, from the current position and the baseline */
    uint8_t width, height;
    uint8_t advance; /* how far it is to the next one */
    uint8_t unused;
};

_Static_assert(sizeof(struct size_entry) == 12 && sizeof(struct glyph_entry) == 12,
               "the structures have to be like those in the files");

static const char *const file_names[FAMILY_COUNT][2][2] = {
    [FAMILY_SERIF] = { { "serif-regular", "serif-italic" }, { "serif-bold", "serif-bold-italic" } },
    [FAMILY_SANS] = { { "sans-regular", "sans-italic" }, { "sans-bold", "sans-bold-italic" } },
    [FAMILY_MONO] = { { "mono-regular", "mono-italic" }, { "mono-bold", "mono-bold-italic" } },
};

static struct face {
    bool is_loaded;
    int count;
    int sizes[MAX_SIZES];
    struct page_font fonts[MAX_SIZES], doubled[MAX_SIZES];
} faces[FAMILY_COUNT][2][2];

/* Characters that the fonts do not have, and what is close to them. An empty text is for those that
 * cannot be seen. */
static const struct {
    uint16_t first, last;
    const char *text;
} replacements[] = {
    { 0x00AD, 0x00AD, "" },   { 0x0300, 0x036F, "" },   { 0x2000, 0x200A, " " },
    { 0x200B, 0x200F, "" },   { 0x2028, 0x202E, "" },   { 0x202F, 0x202F, " " },
    { 0x2032, 0x2032, "'" },  { 0x2033, 0x2033, "\"" }, { 0x203D, 0x203D, "?!" },
    { 0x205F, 0x205F, " " },  { 0x2060, 0x206F, "" },   { 0x2190, 0x2190, "<-" },
    { 0x2191, 0x2191, "^" },  { 0x2192, 0x2192, "->" }, { 0x2193, 0x2193, "v" },
    { 0x2194, 0x2194, "<->" }, { 0x2197, 0x2197, "^" }, { 0x21D0, 0x21D0, "<=" },
    { 0x21D2, 0x21D2, "=>" }, { 0x21E8, 0x21E8, "=>" }, { 0x2217, 0x2217, "*" },
    { 0x2223, 0x2223, "|" },  { 0x223C, 0x223C, "~" },  { 0x2248, 0x2248, "~" },
    { 0x22C5, 0x22C5, "\u00B7" }, { 0x22EE, 0x22EE, ":" }, { 0x22EF, 0x22EF, "\u2026" },
    { 0x2303, 0x2303, "^" },  { 0x2304, 0x2304, "v" },  { 0x2329, 0x2329, "<" },
    { 0x232A, 0x232A, ">" },  { 0x2500, 0x2501, "-" },  { 0x2502, 0x2503, "|" },
    { 0x250C, 0x254B, "+" },  { 0x2550, 0x2550, "=" },  { 0x2551, 0x2551, "|" },
    { 0x2552, 0x256C, "+" },  { 0x25A0, 0x25A1, "\u2022" }, { 0x25AA, 0x25AB, "\u2022" },
    { 0x25B2, 0x25B5, "^" },  { 0x25B6, 0x25BB, ">" },  { 0x25BC, 0x25BF, "v" },
    { 0x25C0, 0x25C5, "<" },  { 0x25C6, 0x25CF, "\u2022" }, { 0x25E6, 0x25E6, "\u2022" },
    { 0x2605, 0x2606, "*" },  { 0x2713, 0x2714, "v" },  { 0x2715, 0x2718, "\u00D7" },
    { 0x2724, 0x274B, "*" },  { 0x276E, 0x276E, "<" },  { 0x276F, 0x276F, ">" },
    { 0x2794, 0x27BE, "->" }, { 0x27E8, 0x27E8, "<" },  { 0x27E9, 0x27E9, ">" },
    { 0x3000, 0x3000, "  " }, { 0xE000, 0xF8FF, "" },   { 0xFB01, 0xFB01, "fi" },
    { 0xFB02, 0xFB02, "fl" }, { 0xFE00, 0xFE0F, "" },   { 0xFEFF, 0xFEFF, "" },
};

static bool fits(uint32_t offset, uint64_t size, size_t length)
{
    return offset <= length && size <= length - offset;
}

/* Check a file and find the sizes in it. Returns whether it is valid. */
static bool read_sizes(struct face *face, const uint8_t *file, size_t length)
{
    const struct font_header *header = (const struct font_header *)file;
    if (length < sizeof(*header) || memcmp(header->magic, "PAGEFONT", 8) != 0 ||
        header->size_count == 0 || header->size_count > MAX_SIZES ||
        !fits(sizeof(*header), header->size_count * sizeof(struct size_entry), length))
        return false;
    const struct size_entry *entries = (const struct size_entry *)(header + 1);
    for (uint32_t i = 0; i < header->size_count; i++) {
        const struct size_entry *entry = &entries[i];
        if (entry->count > 0xFFFF || entry->glyphs % 4 != 0 ||
            !fits(entry->glyphs, entry->count * sizeof(struct glyph_entry), length))
            return false;
        const struct glyph_entry *glyphs = (const struct glyph_entry *)(file + entry->glyphs);
        for (uint32_t j = 0; j < entry->count; j++) {
            if (!fits(glyphs[j].bits, (glyphs[j].width + 7) / 8 * glyphs[j].height, length))
                return false;
        }
        face->sizes[i] = entry->size;
        face->fonts[i] = (struct page_font){ entry->ascent, entry->descent, 1, file, glyphs,
                                             (int)entry->count };
        face->doubled[i] = face->fonts[i];
        face->doubled[i].ascent *= 2;
        face->doubled[i].descent *= 2;
        face->doubled[i].scale = 2;
    }
    face->count = (int)header->size_count;
    return true;
}

static int load(struct face *face, const char *name)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), DIRECTORY "/%s.font", name);
    face->is_loaded = true;
    struct file_status status;
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return fd;
    int error = stat(path, &status);
    uint8_t *file = !error && status.size <= MAX_FILE ? malloc(status.size) : NULL;
    size_t length = 0;
    for (int64_t count; file && length < status.size &&
                        (count = read(fd, file + length, status.size - length)) > 0;)
        length += (size_t)count;
    close(fd);
    if (!file)
        return error ? error : -ENOMEM;
    if (!read_sizes(face, file, length)) {
        face->count = 0;
        free(file);
        return -EINVAL;
    }
    return 0;
}

void fonts_start(void)
{
    const char *name = file_names[FAMILY_SERIF][0][0];
    int error = load(&faces[FAMILY_SERIF][0][0], name);
    if (error) {
        complain("browser", DIRECTORY, error);
        exit(1);
    }
}

const struct page_font *font_get(enum family family, bool bold, bool italic, int size)
{
    struct face *face = &faces[family][bold][italic];
    if (!face->is_loaded)
        load(face, file_names[family][bold][italic]);
    if (face->count == 0)
        face = &faces[FAMILY_SERIF][0][0];
    int best = 0, least = INT32_MAX;
    bool is_doubled = size > face->sizes[face->count - 1] * 5 / 4;
    for (int i = 0; i < face->count; i++) {
        int distance = face->sizes[i] * (is_doubled ? 2 : 1) - size;
        distance = distance < 0 ? -distance : distance;
        if (distance <= least) {
            least = distance;
            best = i;
        }
    }
    return is_doubled ? &face->doubled[best] : &face->fonts[best];
}

static const struct glyph_entry *find_glyph(const struct page_font *font, uint32_t code)
{
    int low = 0, high = font->count - 1;
    if (code >= 0x20 && (int)code - 0x20 <= high && font->glyphs[code - 0x20].code == code)
        return &font->glyphs[code - 0x20];
    while (low <= high) {
        int middle = (low + high) / 2;
        if (font->glyphs[middle].code == code)
            return &font->glyphs[middle];
        if (font->glyphs[middle].code < code)
            low = middle + 1;
        else
            high = middle - 1;
    }
    return NULL;
}

static const char *find_replacement(uint32_t code)
{
    for (size_t i = 0; i < sizeof(replacements) / sizeof(replacements[0]); i++) {
        if (code >= replacements[i].first && code <= replacements[i].last)
            return replacements[i].text;
    }
    return NULL;
}

static void draw_glyph(const struct page_font *font, const struct glyph_entry *glyph, int x,
                       int baseline, uint32_t colour)
{
    draw_bitmap(x + glyph->x * font->scale, baseline - glyph->top * font->scale,
                font->file + glyph->bits, glyph->width, glyph->height, font->scale, colour);
}

/* Go through a text, and draw it if there is a colour. Returns its width. */
static int walk(const struct page_font *font, int x, int baseline, struct text text, int spacing,
                const uint32_t *colour)
{
    int start = x;
    char last[8] = { 0 }; /* a character at the end of the text, which may not be complete */
    for (const char *at = text.start, *end = text.start + text.length; at < end;) {
        uint32_t code = (uint8_t)*at;
        if (code < 0x80) {
            at++;
        } else if (end - at >= 4) {
            code = utf8_next(&at);
        } else {
            size_t left = (size_t)(end - at);
            memset(last, 0, sizeof(last));
            memcpy(last, at, left);
            const char *next = last;
            code = utf8_next(&next);
            at += next - last;
        }
        const struct glyph_entry *glyph = find_glyph(font, code);
        if (glyph) {
            if (colour)
                draw_glyph(font, glyph, x, baseline, *colour);
            x += glyph->advance * font->scale + spacing;
            continue;
        }
        const char *replacement = find_replacement(code);
        if (replacement) {
            struct text other = { replacement, strlen(replacement) };
            if (other.length > 0)
                x += walk(font, x, baseline, other, 0, colour) + spacing;
            continue;
        }
        if (code < ' ')
            continue;
        int width = (font->ascent * 2 / 3 + 2) & ~1; /* something that we have no picture of */
        if (colour)
            draw_outline(x + 1, baseline - font->ascent * 3 / 4, width - 2, font->ascent * 3 / 4,
                         *colour);
        x += width + spacing;
    }
    return x - start;
}

int font_width(const struct page_font *font, struct text text, int spacing)
{
    return walk(font, 0, 0, text, spacing, NULL);
}

void font_draw(const struct page_font *font, int x, int baseline, struct text text, int spacing,
               uint32_t colour)
{
    walk(font, x, baseline, text, spacing, &colour);
}
