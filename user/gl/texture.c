#include "internal.h"

int64_t system_call(uint64_t number, uint64_t a, uint64_t b, uint64_t c, uint64_t d);

/* --- Pixels in memory ------------------------------------------------------ */

/* Which of red, green, blue and alpha the numbers of a pixel are; 4 is the first three at once. */
struct format {
    GLenum name;
    int count;
    uint8_t parts[4];
};

static const struct format *find_format(GLenum name)
{
    static const struct format formats[] = {
        { GL_RED, 1, { 0 } },
        { GL_GREEN, 1, { 1 } },
        { GL_BLUE, 1, { 2 } },
        { GL_ALPHA, 1, { 3 } },
        { GL_RGB, 3, { 0, 1, 2 } },
        { GL_RGBA, 4, { 0, 1, 2, 3 } },
        { GL_BGR, 3, { 2, 1, 0 } },
        { GL_BGRA, 4, { 2, 1, 0, 3 } },
        { GL_LUMINANCE, 1, { 4 } },
        { GL_LUMINANCE_ALPHA, 2, { 4, 3 } },
    };
    for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); i++)
        if (formats[i].name == name)
            return &formats[i];
    return NULL;
}

/* The bytes of a number, or 0 for unknown types. */
static size_t number_size(GLenum type)
{
    switch (type) {
    case GL_BYTE:
    case GL_UNSIGNED_BYTE: return 1;
    case GL_SHORT:
    case GL_UNSIGNED_SHORT: return 2;
    case GL_INT:
    case GL_UNSIGNED_INT:
    case GL_FLOAT: return 4;
    default: return 0;
    }
}

static size_t row_size(const struct pixel_storage *storage, int width, size_t pixel_size,
                       size_t part_size)
{
    size_t size = (size_t)(storage->row_length ? storage->row_length : width) * pixel_size;
    size_t alignment = (size_t)storage->alignment;
    return part_size >= alignment ? size : (size + alignment - 1) / alignment * alignment;
}

static uint8_t to_byte(double value)
{
    return value >= 1 ? 255 : value > 0 ? (uint8_t)(value * 255 + 0.5) : 0;
}

static uint8_t load(const uint8_t *data, GLenum type)
{
    switch (type) {
    case GL_BYTE: return to_byte((2 * *(const GLbyte *)data + 1) / 255.0);
    case GL_UNSIGNED_BYTE: return *data;
    case GL_SHORT: return to_byte((2 * *(const GLshort *)data + 1) / 65535.0);
    case GL_UNSIGNED_SHORT: return to_byte(*(const GLushort *)data / 65535.0);
    case GL_INT: return to_byte((2.0 * *(const GLint *)data + 1) / 4294967295.0);
    case GL_UNSIGNED_INT: return to_byte(*(const GLuint *)data / 4294967295.0);
    default: return to_byte(*(const GLfloat *)data);
    }
}

static void store(uint8_t *data, GLenum type, int value)
{
    switch (type) {
    case GL_BYTE: *(GLbyte *)data = (GLbyte)(value / 2); break;
    case GL_UNSIGNED_BYTE: *data = (uint8_t)value; break;
    case GL_SHORT: *(GLshort *)data = (GLshort)(value * 0x7FFF / 255); break;
    case GL_UNSIGNED_SHORT: *(GLushort *)data = (GLushort)(value * 0x101); break;
    case GL_INT: *(GLint *)data = (GLint)(value * (int64_t)0x7FFFFFFF / 255); break;
    case GL_UNSIGNED_INT: *(GLuint *)data = (GLuint)value * 0x1010101u; break;
    default: *(GLfloat *)data = (float)value / 255.0f; break;
    }
}

/* Where red, green, blue and alpha are in 0xAARRGGBB. */
static const uint8_t shifts[4] = { 16, 8, 0, 24 };

bool gl_unpack_pixels(GLenum format_name, GLenum type, int width, int height, const void *pixels,
                      uint32_t *colours)
{
    const struct format *format = find_format(format_name);
    size_t part_size = number_size(type);
    if (!format || part_size == 0)
        return false;
    size_t pixel_size = part_size * (size_t)format->count;
    size_t pitch = row_size(&gl.unpack, width, pixel_size, part_size);
    const uint8_t *start = (const uint8_t *)pixels + (size_t)gl.unpack.skip_rows * pitch +
                           (size_t)gl.unpack.skip_pixels * pixel_size;
    for (int row = 0; row < height; row++) {
        const uint8_t *data = start + (size_t)row * pitch;
        for (int column = 0; column < width; column++) {
            uint32_t colour = 0xFF000000;
            for (int i = 0; i < format->count; i++, data += part_size) {
                uint32_t value = load(data, type);
                int part = format->parts[i];
                if (part == 4)
                    colour = (colour & 0xFF000000) | value * 0x010101;
                else
                    colour = (colour & ~(0xFFu << shifts[part])) | value << shifts[part];
            }
            *colours++ = colour;
        }
    }
    return true;
}

bool gl_pack_pixels(GLenum format_name, GLenum type, int width, int height, const uint32_t *colours,
                    void *pixels)
{
    const struct format *format = find_format(format_name);
    size_t part_size = number_size(type);
    if (!format || part_size == 0)
        return false;
    size_t pixel_size = part_size * (size_t)format->count;
    size_t pitch = row_size(&gl.pack, width, pixel_size, part_size);
    uint8_t *start = (uint8_t *)pixels + (size_t)gl.pack.skip_rows * pitch +
                     (size_t)gl.pack.skip_pixels * pixel_size;
    for (int row = 0; row < height; row++) {
        uint8_t *data = start + (size_t)row * pitch;
        for (int column = 0; column < width; column++) {
            uint32_t colour = *colours++;
            for (int i = 0; i < format->count; i++, data += part_size) {
                int part = format->parts[i];
                int value;
                if (part == 4) {
                    value = (int)((colour >> 16 & 0xFF) + (colour >> 8 & 0xFF) + (colour & 0xFF));
                    value = value > 255 ? 255 : value; /* yes, it is the sum */
                } else {
                    value = (int)(colour >> shifts[part] & 0xFF);
                }
                store(data, type, value);
            }
        }
    }
    return true;
}

void glPixelStorei(GLenum name, GLint value)
{
    REQUIRE_OUTSIDE();
    struct pixel_storage *storage = name >= GL_PACK_ROW_LENGTH ? &gl.pack : &gl.unpack;
    switch (name) {
    case GL_PACK_ALIGNMENT:
    case GL_UNPACK_ALIGNMENT:
        if (value != 1 && value != 2 && value != 4 && value != 8)
            gl_fail(GL_INVALID_VALUE);
        else
            storage->alignment = value;
        return;
    case GL_PACK_ROW_LENGTH:
    case GL_UNPACK_ROW_LENGTH:
    case GL_PACK_SKIP_ROWS:
    case GL_UNPACK_SKIP_ROWS:
    case GL_PACK_SKIP_PIXELS:
    case GL_UNPACK_SKIP_PIXELS: break;
    default:
        gl_fail(GL_INVALID_ENUM);
        return;
    }
    if (value < 0)
        gl_fail(GL_INVALID_VALUE);
    else if (name == GL_PACK_ROW_LENGTH || name == GL_UNPACK_ROW_LENGTH)
        storage->row_length = value;
    else if (name == GL_PACK_SKIP_ROWS || name == GL_UNPACK_SKIP_ROWS)
        storage->skip_rows = value;
    else
        storage->skip_pixels = value;
}

void glPixelStoref(GLenum name, GLfloat value)
{
    glPixelStorei(name, (GLint)floorf(value + 0.5f));
}

/* --- Textures -------------------------------------------------------------- */

void gl_init_texture(struct texture *texture, GLuint name)
{
    *texture = (struct texture){
        .object = { .name = name },
        .format = GL_LUMINANCE,
        .min_filter = GL_NEAREST_MIPMAP_LINEAR,
        .mag_filter = GL_LINEAR,
        .wrap_s = GL_REPEAT,
        .wrap_t = GL_REPEAT,
        .priority = 1,
        .card_number = -1,
    };
}

/* Before a texture changes or goes, everything has to be drawn that needs it as it is. */
static void finish_using(const struct texture *texture)
{
    if (texture->is_in_batch)
        gl_flush_batch();
    gl.has_new_state = true;
}

static int next_level_size(int size)
{
    return size > 1 ? size / 2 : 1;
}

/* Find out which levels can be used. */
static void count_levels(struct texture *texture)
{
    int count = 0;
    const struct level *levels = texture->levels;
    while (count < GPU_MAX_LEVELS && levels[count].colours) {
        if (count > 0 && (levels[count].width != next_level_size(levels[count - 1].width) ||
                          levels[count].height != next_level_size(levels[count - 1].height)))
            break;
        count++;
        /* Anything after this is from before, when the texture was larger. */
        if (levels[count - 1].width == 1 && levels[count - 1].height == 1)
            break;
    }
    texture->usable_levels = count;
}

struct texture *gl_active_texture(void)
{
    struct texture *texture = gl.texture;
    int count = texture->usable_levels;
    if (count == 0)
        return NULL;
    /* If it needs the smaller levels, all of them must be there. */
    const struct level *last = &texture->levels[count - 1];
    if (texture->min_filter != GL_NEAREST && texture->min_filter != GL_LINEAR &&
        (last->width != 1 || last->height != 1))
        return NULL;
    return texture;
}

static void free_levels(struct texture *texture)
{
    for (int i = 0; i < GPU_MAX_LEVELS; i++)
        free(texture->levels[i].colours);
}

void gl_free_textures(void)
{
    for (int i = 0; i < BUCKETS; i++) {
        for (struct object *object = gl.textures.buckets[i], *next; object; object = next) {
            next = object->next;
            free_levels((struct texture *)object);
            free(object);
        }
    }
    free_levels(&gl.unnamed);
}

/* --- The card -------------------------------------------------------------- */

static struct texture *uploaded[GPU_MAX_TEXTURES]; /* by their numbers there */
static int last_number;

static void forget_upload(struct texture *texture)
{
    if (texture->card_number < 0)
        return;
    uploaded[texture->card_number] = NULL;
    texture->card_number = -1;
    texture->is_up_to_date = false;
}

void gl_forget_uploads(void)
{
    for (int i = 0; i < GPU_MAX_TEXTURES; i++)
        if (uploaded[i])
            forget_upload(uploaded[i]);
    last_number = 0;
}

static void free_uploads(void)
{
    for (int i = 0; i < GPU_MAX_TEXTURES; i++)
        if (uploaded[i])
            system_call(SYS_GPU_TEXTURE, (uint64_t)gl.card, (uint64_t)i, 0, 0);
    gl_forget_uploads();
}

/* Give a texture a number on the card. */
static void choose_number(struct texture *texture)
{
    for (int i = 0; i < GPU_MAX_TEXTURES; i++) {
        int number = (last_number + i) % GPU_MAX_TEXTURES;
        if (!uploaded[number]) {
            uploaded[number] = texture;
            texture->card_number = number;
            last_number = number + 1;
            return;
        }
    }
    free_uploads();
    choose_number(texture);
}

int gl_upload_texture(struct texture *texture)
{
    if (texture->is_up_to_date)
        return texture->card_number;
    struct gpu_texture description = {
        .width = (uint32_t)texture->levels[0].width,
        .height = (uint32_t)texture->levels[0].height,
        .level_count = (uint32_t)texture->usable_levels,
    };
    for (int i = 0; i < texture->usable_levels; i++)
        description.levels[i] = texture->levels[i].colours;
    int error = 0;
    for (int attempt = 0; attempt < 2; attempt++) {
        if (texture->card_number < 0)
            choose_number(texture);
        error = (int)system_call(SYS_GPU_TEXTURE, (uint64_t)gl.card,
                                 (uint64_t)texture->card_number, (uint64_t)&description, 0);
        if (error != -ENOMEM)
            break;
        free_uploads(); /* others may not be needed any more */
    }
    if (error != 0) {
        forget_upload(texture);
        return -1;
    }
    texture->is_up_to_date = true;
    return texture->card_number;
}

/* --- Names ----------------------------------------------------------------- */

/* Get a texture, which is created if there is none with this name. */
static struct texture *obtain(GLuint name)
{
    if (name == 0)
        return &gl.unnamed;
    struct object *object = gl_find(&gl.textures, name);
    if (object)
        return (struct texture *)object;
    struct texture *texture = malloc(sizeof(*texture));
    if (!texture) {
        gl_fail(GL_OUT_OF_MEMORY);
        return NULL;
    }
    gl_init_texture(texture, name);
    gl_insert(&gl.textures, &texture->object);
    return texture;
}

void glGenTextures(GLsizei count, GLuint *names)
{
    REQUIRE_OUTSIDE();
    if (count < 0) {
        gl_fail(GL_INVALID_VALUE);
        return;
    }
    for (int i = 0; i < count; i++) {
        names[i] = gl_free_names(&gl.textures, 1);
        if (names[i] == 0 || !obtain(names[i])) {
            gl_fail(GL_OUT_OF_MEMORY);
            return;
        }
    }
}

void glDeleteTextures(GLsizei count, const GLuint *names)
{
    REQUIRE_OUTSIDE();
    if (count < 0) {
        gl_fail(GL_INVALID_VALUE);
        return;
    }
    for (int i = 0; i < count; i++) {
        struct texture *texture = (struct texture *)gl_find(&gl.textures, names[i]);
        if (!texture)
            continue;
        finish_using(texture);
        if (texture->card_number >= 0) {
            system_call(SYS_GPU_TEXTURE, (uint64_t)gl.card, (uint64_t)texture->card_number, 0, 0);
            forget_upload(texture);
        }
        if (gl.texture == texture)
            gl.texture = &gl.unnamed;
        gl_take_out(&gl.textures, &texture->object);
        free_levels(texture);
        free(texture);
    }
}

GLboolean glIsTexture(GLuint name)
{
    return !gl_is_inside() && gl_find(&gl.textures, name) != NULL;
}

static bool is_target(GLenum target, GLenum expected)
{
    if (target != expected)
        gl_fail(GL_INVALID_ENUM);
    return target == expected;
}

void glBindTexture(GLenum target, GLuint name)
{
    if (RECORD(OP_BIND_TEXTURE, I(target), I(name)))
        return;
    REQUIRE_OUTSIDE();
    if (!is_target(target, GL_TEXTURE_2D))
        return;
    struct texture *texture = obtain(name);
    if (!texture)
        return;
    gl.texture = texture;
    gl.has_new_state = true;
}

/* --- Images ---------------------------------------------------------------- */

/* The first versions of GL said how many numbers a pixel has, instead of which ones. */
static GLenum basic_format(GLint components)
{
    switch (components) {
    case 1:
    case GL_LUMINANCE:
    case GL_LUMINANCE8:
    case 0x803F: /* the same with 4, 12 or 16 bits */
    case 0x8041:
    case 0x8042: return GL_LUMINANCE;
    case 2:
    case GL_LUMINANCE_ALPHA:
    case GL_LUMINANCE8_ALPHA8:
    case 0x8043:
    case 0x8044:
    case 0x8046:
    case 0x8047:
    case 0x8048: return GL_LUMINANCE_ALPHA;
    case GL_INTENSITY:
    case 0x804A:
    case GL_INTENSITY8:
    case 0x804C:
    case 0x804D: return GL_INTENSITY;
    case GL_ALPHA:
    case 0x803B:
    case GL_ALPHA8:
    case 0x803D:
    case 0x803E: return GL_ALPHA;
    case 3:
    case GL_RGB:
    case 0x2A10: /* with 2 to 16 bits for each of them */
    case 0x804F:
    case 0x8050:
    case GL_RGB8:
    case 0x8052:
    case 0x8053:
    case 0x8054: return GL_RGB;
    case 4:
    case GL_RGBA:
    case 0x8055:
    case 0x8056:
    case 0x8057:
    case GL_RGBA8:
    case 0x8059:
    case 0x805A:
    case 0x805B: return GL_RGBA;
    default: return 0;
    }
}

/* What the format does not have becomes 1, and red is what counts for grey. Then only the formula
 * for using a colour depends on the format. */
static uint32_t adapt(uint32_t colour, GLenum format)
{
    uint32_t red = colour >> 16 & 0xFF;
    switch (format) {
    case GL_LUMINANCE: return 0xFF000000 | red * 0x010101;
    case GL_LUMINANCE_ALPHA: return (colour & 0xFF000000) | red * 0x010101;
    case GL_INTENSITY: return red * 0x01010101;
    case GL_ALPHA: return colour | 0xFFFFFF;
    case GL_RGB: return colour | 0xFF000000;
    default: return colour;
    }
}

static bool is_power_of_two(int size)
{
    return size > 0 && (size & (size - 1)) == 0;
}

/* Convert an image. Returns NULL if there is no memory or none is needed, and after an error. */
static uint32_t *convert(GLenum format, GLenum type, int width, int height, const void *pixels,
                         bool *failed)
{
    *failed = true;
    if (!find_format(format) || number_size(type) == 0) {
        gl_fail(GL_INVALID_ENUM);
        return NULL;
    }
    *failed = false;
    if (!pixels || width == 0 || height == 0)
        return NULL;
    uint32_t *colours = malloc((size_t)width * (size_t)height * sizeof(*colours));
    if (!colours) {
        *failed = true;
        gl_fail(GL_OUT_OF_MEMORY);
        return NULL;
    }
    gl_unpack_pixels(format, type, width, height, pixels, colours);
    return colours;
}

void glTexImage2D(GLenum target, GLint level, GLint components, GLsizei width, GLsizei height,
                  GLint border, GLenum format, GLenum type, const GLvoid *pixels)
{
    if (gl_is_inside() || !is_target(target, GL_TEXTURE_2D))
        return;
    GLenum basic = basic_format(components);
    if (level < 0 || level >= GPU_MAX_LEVELS || border != 0 || !basic || width < 0 || height < 0 ||
        width > GPU_MAX_TEXTURE_SIZE >> level || height > GPU_MAX_TEXTURE_SIZE >> level ||
        (width > 0 && !is_power_of_two(width)) || (height > 0 && !is_power_of_two(height))) {
        gl_fail(GL_INVALID_VALUE);
        return;
    }
    bool failed;
    uint32_t *colours = convert(format, type, width, height, pixels, &failed);
    if (failed)
        return;
    union word words[] = { I(level), I(basic), I(width), I(height), I(colours != NULL) };
    size_t size = colours ? (size_t)width * (size_t)height * sizeof(*colours) : 0;
    if (!gl.recording || !gl_record(OP_TEXTURE_IMAGE, words, 5, colours, size))
        gl_set_image(level, basic, width, height, colours);
    free(colours);
}

void gl_set_image(int number, GLenum format, int width, int height, const uint32_t *colours)
{
    struct texture *texture = gl.texture;
    finish_using(texture);
    struct level *level = &texture->levels[number];
    size_t count = (size_t)width * (size_t)height;
    if (level->width != width || level->height != height || !level->colours) {
        free(level->colours);
        *level = (struct level){ .width = width, .height = height };
        if (count > 0) {
            level->colours = malloc(count * sizeof(*colours));
            if (!level->colours)
                gl_fail(GL_OUT_OF_MEMORY);
        }
    }
    if (level->colours)
        for (size_t i = 0; i < count; i++)
            level->colours[i] = colours ? adapt(colours[i], format) : 0;
    if (number == 0)
        texture->format = format;
    texture->is_up_to_date = false;
    count_levels(texture);
}

void glTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height,
                     GLenum format, GLenum type, const GLvoid *pixels)
{
    if (gl_is_inside() || !is_target(target, GL_TEXTURE_2D))
        return;
    if (level < 0 || level >= GPU_MAX_LEVELS || width < 0 || height < 0 || x < 0 || y < 0 ||
        width > GPU_MAX_TEXTURE_SIZE || height > GPU_MAX_TEXTURE_SIZE) {
        gl_fail(GL_INVALID_VALUE);
        return;
    }
    bool failed;
    uint32_t *colours = convert(format, type, width, height, pixels, &failed);
    if (!colours)
        return;
    union word words[] = { I(level), I(x), I(y), I(width), I(height) };
    size_t size = (size_t)width * (size_t)height * sizeof(*colours);
    if (!gl.recording || !gl_record(OP_TEXTURE_PART, words, 5, colours, size))
        gl_change_image(level, x, y, width, height, colours);
    free(colours);
}

void gl_change_image(int number, int x, int y, int width, int height, const uint32_t *colours)
{
    struct texture *texture = gl.texture;
    struct level *level = &texture->levels[number];
    if (!level->colours) {
        gl_fail(GL_INVALID_OPERATION);
        return;
    }
    if (x > level->width - width || y > level->height - height) {
        gl_fail(GL_INVALID_VALUE);
        return;
    }
    finish_using(texture);
    for (int row = 0; row < height; row++) {
        uint32_t *target = level->colours + (size_t)(y + row) * (size_t)level->width + x;
        for (int column = 0; column < width; column++)
            target[column] = adapt(*colours++, texture->format);
    }
    texture->is_up_to_date = false;
}

/* --- Parameters ------------------------------------------------------------ */

void glTexParameterfv(GLenum target, GLenum name, const GLfloat *source)
{
    float values[4] = { 0 };
    memcpy(values, source, (name == GL_TEXTURE_BORDER_COLOR ? 4 : 1) * sizeof(float));
    if (RECORD(OP_TEXTURE_PARAMETER, I(target), I(name), F(values[0]), F(values[1]), F(values[2]),
               F(values[3])))
        return;
    REQUIRE_OUTSIDE();
    if (!is_target(target, GL_TEXTURE_2D))
        return;
    struct texture *texture = gl.texture;
    GLenum value = (GLenum)values[0];
    switch (name) {
    case GL_TEXTURE_MIN_FILTER:
        if (value != GL_NEAREST && value != GL_LINEAR &&
            (value < GL_NEAREST_MIPMAP_NEAREST || value > GL_LINEAR_MIPMAP_LINEAR))
            gl_fail(GL_INVALID_ENUM);
        else
            texture->min_filter = value;
        break;
    case GL_TEXTURE_MAG_FILTER:
        if (value != GL_NEAREST && value != GL_LINEAR)
            gl_fail(GL_INVALID_ENUM);
        else
            texture->mag_filter = value;
        break;
    case GL_TEXTURE_WRAP_S:
    case GL_TEXTURE_WRAP_T:
        /* There are no borders, so GL_CLAMP means the pixels at the edge as well. */
        if (value != GL_REPEAT && value != GL_CLAMP && value != GL_CLAMP_TO_EDGE)
            gl_fail(GL_INVALID_ENUM);
        else if (name == GL_TEXTURE_WRAP_S)
            texture->wrap_s = value;
        else
            texture->wrap_t = value;
        break;
    case GL_TEXTURE_BORDER_COLOR: memcpy(texture->border, values, sizeof(values)); break;
    case GL_TEXTURE_PRIORITY: texture->priority = values[0]; break;
    default: gl_fail(GL_INVALID_ENUM);
    }
    gl.has_new_state = true;
}

void glTexParameteriv(GLenum target, GLenum name, const GLint *values)
{
    float converted[4] = { 0 };
    if (name == GL_TEXTURE_BORDER_COLOR)
        for (int i = 0; i < 4; i++)
            converted[i] = (float)((2.0 * values[i] + 1) / 4294967295.0);
    else
        converted[0] = (float)values[0];
    glTexParameterfv(target, name, converted);
}

void glTexParameterf(GLenum target, GLenum name, GLfloat value)
{
    if (name == GL_TEXTURE_BORDER_COLOR)
        gl_fail(GL_INVALID_ENUM);
    else
        glTexParameterfv(target, name, &value);
}

void glTexParameteri(GLenum target, GLenum name, GLint value)
{
    glTexParameterf(target, name, (float)value);
}

void glTexEnvfv(GLenum target, GLenum name, const GLfloat *source)
{
    float values[4] = { 0 };
    memcpy(values, source, (name == GL_TEXTURE_ENV_COLOR ? 4 : 1) * sizeof(float));
    if (RECORD(OP_ENVIRONMENT, I(target), I(name), F(values[0]), F(values[1]), F(values[2]),
               F(values[3])))
        return;
    REQUIRE_OUTSIDE();
    if (!is_target(target, GL_TEXTURE_ENV))
        return;
    GLenum mode = (GLenum)values[0];
    if (name == GL_TEXTURE_ENV_COLOR) {
        for (int i = 0; i < 4; i++)
            gl.environment_colour[i] = values[i] > 1 ? 1 : values[i] > 0 ? values[i] : 0;
    } else if (name == GL_TEXTURE_ENV_MODE &&
               (mode == GL_MODULATE || mode == GL_REPLACE || mode == GL_DECAL || mode == GL_BLEND ||
                mode == GL_ADD)) {
        gl.environment = mode;
    } else {
        gl_fail(GL_INVALID_ENUM);
    }
    gl.has_new_state = true;
}

void glTexEnviv(GLenum target, GLenum name, const GLint *values)
{
    float converted[4] = { 0 };
    if (name == GL_TEXTURE_ENV_COLOR)
        for (int i = 0; i < 4; i++)
            converted[i] = (float)((2.0 * values[i] + 1) / 4294967295.0);
    else
        converted[0] = (float)values[0];
    glTexEnvfv(target, name, converted);
}

void glTexEnvf(GLenum target, GLenum name, GLfloat value)
{
    if (name == GL_TEXTURE_ENV_COLOR)
        gl_fail(GL_INVALID_ENUM);
    else
        glTexEnvfv(target, name, &value);
}

void glTexEnvi(GLenum target, GLenum name, GLint value)
{
    glTexEnvf(target, name, (float)value);
}
