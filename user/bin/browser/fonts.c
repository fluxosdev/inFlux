#include "browser.h"
#include "lib/unicode.h"

/* Drawing text on pages. The library in user/picture reads the fonts. */

void fonts_start(void)
{
    int error = fonts_check();
    if (error) {
        complain("browser", "/usr/share/fonts", error);
        exit(1);
    }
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
        const struct glyph_entry *glyph = font_find_glyph(font, code);
        if (glyph) {
            if (colour)
                draw_glyph(font, glyph, x, baseline, *colour);
            x += glyph->advance * font->scale + spacing;
            continue;
        }
        const char *replacement = font_replacement(code);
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
