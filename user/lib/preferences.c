#include <display.h>
#include <preferences.h>

void load_preferences(const char *path, char text[PREFERENCES_SIZE])
{
    int64_t length = 0;
    int fd = open(path, O_RDONLY);
    if (fd >= 0) {
        length = read(fd, text, PREFERENCES_SIZE - 1);
        close(fd);
    }
    text[length > 0 ? length : 0] = '\0';
}

/* Find what follows after "name=", or return NULL. If it is there several times, the last one
 * counts. */
static const char *find(const char *text, const char *name)
{
    size_t length = strlen(name);
    const char *found = NULL;
    for (const char *line = text; *line;) {
        if (strncmp(line, name, length) == 0 && line[length] == '=')
            found = line + length + 1;
        while (*line && *line != '\n')
            line++;
        if (*line)
            line++;
    }
    return found;
}

static bool is_end(char c)
{
    return c == '\0' || c == '\n';
}

/* Returns where the number ends, or NULL if there is none or it is too large. */
static const char *read_digits(const char *text, uint32_t max, uint32_t *number)
{
    uint64_t result = 0;
    const char *c = text;
    for (; *c >= '0' && *c <= '9'; c++) {
        result = result * 10 + (uint64_t)(*c - '0');
        if (result > max)
            return NULL;
    }
    *number = (uint32_t)result;
    return c == text ? NULL : c;
}

void take_preference(const char *text, const char *name, uint32_t max, uint32_t *value)
{
    uint32_t number;
    const char *found = find(text, name), *end = found ? read_digits(found, max, &number) : NULL;
    if (end && is_end(*end))
        *value = number;
}

void take_preferred_colour(const char *text, const char *name, uint32_t *colour)
{
    const char *found = find(text, name);
    uint32_t result = 0;
    for (int i = 0; i < 6; i++) {
        char c = found ? found[i] : '\0', letter = (char)(c | 0x20);
        if (c >= '0' && c <= '9')
            result = result << 4 | (uint32_t)(c - '0');
        else if (letter >= 'a' && letter <= 'f')
            result = result << 4 | (uint32_t)(letter - 'a' + 10);
        else
            return;
    }
    if (is_end(found[6]))
        *colour = result;
}

const char *read_mode(const char *text, struct display_mode *mode)
{
    uint32_t width, height;
    const char *end = read_digits(text, MAX_DISPLAY_SIZE, &width);
    if (!end || *end != 'x')
        return NULL;
    end = read_digits(end + 1, MAX_DISPLAY_SIZE, &height);
    if (end)
        *mode = (struct display_mode){ (int)width, (int)height };
    return end;
}

void take_preferred_mode(const char *text, const char *name, struct display_mode *mode)
{
    struct display_mode result;
    const char *found = find(text, name), *end = found ? read_mode(found, &result) : NULL;
    if (end && is_end(*end))
        *mode = result;
}

void take_preferred_path(const char *text, const char *name, char path[PATH_MAX])
{
    const char *found = find(text, name);
    size_t length = 0;
    while (found && !is_end(found[length]))
        length++;
    if (length == 0 || length >= PATH_MAX || found[0] != '/')
        return;
    memcpy(path, found, length);
    path[length] = '\0';
}

int save_preferences(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0)
        return fd;
    int error = write_all(fd, text, strlen(text));
    int close_error = close(fd);
    return error ? error : close_error;
}
