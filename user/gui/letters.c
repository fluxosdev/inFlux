#include <gui.h>

/*
 * The fonts of the desktop in two and three times their size, for when everything is drawn that much
 * larger. They are only read then. The file has, with all numbers in little-endian order:
 *
 *     8 bytes "LETTERS1"
 *     192 letters for each of: twice and three times the size; regular and bold; crisp and smooth
 *     their pixels, row by row, where each row starts with a new byte, and the leftmost pixel is in
 *     the highest bits: one bit for crisp ones, or four, which are how much of the pixel is covered
 */

#define LETTERS_FILE "/usr/share/fonts/desktop.letters"
#define MAX_FILE     (1u << 20)

struct letters_file {
    char magic[8];
    struct letter letters[MAX_DISPLAY_SCALE - 1][2][2][LETTER_COUNT];
    uint8_t pixels[];
};

static bool is_usable(const struct letters_file *file, size_t size)
{
    if (size < sizeof(*file) || memcmp(file->magic, "LETTERS1", sizeof(file->magic)) != 0)
        return false;
    const struct letter *letters = &file->letters[0][0][0][0];
    for (size_t i = 0; i < sizeof(file->letters) / sizeof(*letters); i++) {
        size_t bits = i / LETTER_COUNT % 2 ? 4 : 1;
        size_t length = (letters[i].width * bits + 7) / 8 * letters[i].height;
        if (letters[i].pixels > size || length > size - letters[i].pixels)
            return false;
    }
    return true;
}

static const struct letters_file *read_file(void)
{
    struct file_status status;
    if (stat(LETTERS_FILE, &status) || status.size > MAX_FILE)
        return NULL;
    int fd = open(LETTERS_FILE, O_RDONLY);
    char *data = fd >= 0 ? malloc(status.size + 1) : NULL;
    size_t size = 0;
    for (int64_t count; data && size < status.size &&
                        (count = read(fd, data + size, status.size - size)) > 0;)
        size += (size_t)count;
    if (fd >= 0)
        close(fd);
    if (data && is_usable((const struct letters_file *)data, size))
        return (const struct letters_file *)data;
    free(data);
    return NULL;
}

const struct letter *find_letter(const struct font *font, int scale, bool is_smooth, int glyph,
                                 const uint8_t **pixels)
{
    static const struct letters_file *file;
    static bool is_read;
    if (scale < 2 || scale > MAX_DISPLAY_SCALE)
        return NULL;
    if (!is_read)
        file = read_file();
    is_read = true;
    if (!file)
        return NULL;
    const struct letter *letter = &file->letters[scale - 2][font == &font_bold][is_smooth][glyph];
    *pixels = (const uint8_t *)file + letter->pixels;
    return letter;
}
