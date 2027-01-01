#include "internal.h"

/* Triangles are collected, and only drawn when there are many of them, or when somebody wants to see
 * the image. This also is where their state is translated into what the card needs to know. */

int64_t system_call_5(uint64_t number, uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e);

int gl_init_batch(void)
{
    gl.batch = malloc(GPU_MAX_VERTICES * sizeof(*gl.batch));
    gl.draws = malloc(GPU_MAX_DRAWS * sizeof(*gl.draws));
    gl.draw_textures = malloc(GPU_MAX_DRAWS * sizeof(struct texture *));
    return gl.batch && gl.draws && gl.draw_textures ? 0 : -ENOMEM;
}

void gl_free_batch(void)
{
    free(gl.batch);
    free(gl.draws);
    free(gl.draw_textures);
}

/* --- Drawing --------------------------------------------------------------- */

/* Let the card draw everything, after getting all the textures there. */
static int draw_with_card(void)
{
    for (int i = 0; i < gl.draw_count; i++) {
        struct texture *texture = gl.draw_textures[i];
        if (!texture)
            continue;
        int number = gl_upload_texture(texture);
        if (number < 0)
            gl_fail(GL_OUT_OF_MEMORY);
        gl.draws[i].texture = number;
    }
    /* Uploading one can throw out others if there are too many, even some from above. Those have to
     * be drawn separately then. */
    for (int first = 0; first < gl.draw_count;) {
        int end = first;
        while (end < gl.draw_count) {
            struct texture *texture = gl.draw_textures[end];
            if (texture && gl.draws[end].texture >= 0 &&
                (!texture->is_up_to_date || texture->card_number != gl.draws[end].texture))
                break;
            end++;
        }
        if (end == first) {
            gl.draws[first].texture = gl_upload_texture(gl.draw_textures[first]);
            continue;
        }
        int error = (int)system_call_5(SYS_GPU_DRAW, (uint64_t)gl.card,
                                       (uint64_t)&gl.draws[first], (uint64_t)(end - first),
                                       (uint64_t)gl.batch, (uint64_t)gl.batch_count);
        if (error != 0)
            return error;
        first = end;
    }
    return 0;
}

void gl_flush_batch(void)
{
    if (gl.draw_count == 0)
        return;
    if (gl.width > 0 && gl.card >= 0) {
        if (draw_with_card() != 0) {
            gl_lose_card();
            return;
        }
        gl.is_read = false;
    } else if (gl.width > 0) {
        for (int i = 0; i < gl.draw_count; i++)
            gl_rasterize(&gl.draws[i], gl.draw_textures[i], gl.batch);
    }
    for (int i = 0; i < gl.draw_count; i++)
        if (gl.draw_textures[i])
            gl.draw_textures[i]->is_in_batch = false;
    gl.batch_count = gl.draw_count = 0;
    gl.has_new_state = true;
}

/* --- State ----------------------------------------------------------------- */

/* The numbers for comparisons are in the same order. */
static uint32_t comparison(GLenum function)
{
    return function - GL_NEVER + GPU_NEVER;
}

static uint32_t factor(GLenum name)
{
    switch (name) {
    case GL_ZERO: return GPU_ZERO;
    case GL_ONE: return GPU_ONE;
    case GL_SRC_COLOR: return GPU_SOURCE_COLOUR;
    case GL_ONE_MINUS_SRC_COLOR: return GPU_ONE_MINUS_SOURCE_COLOUR;
    case GL_SRC_ALPHA: return GPU_SOURCE_ALPHA;
    case GL_ONE_MINUS_SRC_ALPHA: return GPU_ONE_MINUS_SOURCE_ALPHA;
    case GL_DST_ALPHA: return GPU_TARGET_ALPHA;
    case GL_ONE_MINUS_DST_ALPHA: return GPU_ONE_MINUS_TARGET_ALPHA;
    case GL_DST_COLOR: return GPU_TARGET_COLOUR;
    case GL_ONE_MINUS_DST_COLOR: return GPU_ONE_MINUS_TARGET_COLOUR;
    default: return GPU_SOURCE_ALPHA_SATURATE;
    }
}

static uint32_t filter(GLenum name)
{
    switch (name) {
    case GL_NEAREST: return GPU_NEAREST;
    case GL_LINEAR: return GPU_LINEAR;
    case GL_NEAREST_MIPMAP_NEAREST: return GPU_NEAREST_IN_NEAREST_LEVEL;
    case GL_LINEAR_MIPMAP_NEAREST: return GPU_LINEAR_IN_NEAREST_LEVEL;
    case GL_NEAREST_MIPMAP_LINEAR: return GPU_NEAREST_BETWEEN_LEVELS;
    default: return GPU_LINEAR_BETWEEN_LEVELS;
    }
}

/* How a texture changes the colour depends on what its images contain. */
static void describe_texture(struct gpu_draw *draw, const struct texture *texture)
{
    bool has_colour = texture->format != GL_ALPHA;
    bool has_alpha = texture->format != GL_RGB && texture->format != GL_LUMINANCE;
    uint32_t colour, alpha = GPU_MODULATE;
    switch (gl.environment) {
    case GL_REPLACE: colour = alpha = GPU_TEXTURE; break;
    case GL_ADD:
        colour = GPU_ADD;
        if (texture->format == GL_INTENSITY)
            alpha = GPU_ADD;
        break;
    case GL_BLEND:
        colour = GPU_BLEND;
        if (texture->format == GL_INTENSITY)
            alpha = GPU_BLEND;
        break;
    case GL_DECAL:
        colour = GPU_DECAL;
        alpha = GPU_FRAGMENT;
        break;
    default: colour = GPU_MODULATE;
    }
    draw->combine_colour = has_colour ? colour : GPU_FRAGMENT;
    draw->combine_alpha = has_alpha ? alpha : GPU_FRAGMENT;
    memcpy(draw->texture_constant, gl.environment_colour, sizeof(draw->texture_constant));
    draw->min_filter = filter(texture->min_filter);
    draw->mag_filter = filter(texture->mag_filter);
    draw->wrap_s = texture->wrap_s == GL_REPEAT ? GPU_REPEAT : GPU_CLAMP;
    draw->wrap_t = texture->wrap_t == GL_REPEAT ? GPU_REPEAT : GPU_CLAMP;
}

/* The part of the image that can change, from the top left. Returns whether there is one. */
static bool describe_scissor(struct gpu_draw *draw)
{
    int64_t left = 0, bottom = 0, right = gl.width, top = gl.height;
    if (gl.scissor_test) {
        if (gl.scissor[0] > left)
            left = gl.scissor[0];
        if (gl.scissor[1] > bottom)
            bottom = gl.scissor[1];
        if ((int64_t)gl.scissor[0] + gl.scissor[2] < right)
            right = (int64_t)gl.scissor[0] + gl.scissor[2];
        if ((int64_t)gl.scissor[1] + gl.scissor[3] < top)
            top = (int64_t)gl.scissor[1] + gl.scissor[3];
    }
    if (left >= right || bottom >= top)
        return false;
    draw->scissor_x = (uint32_t)left;
    draw->scissor_y = (uint32_t)(gl.height - top);
    draw->scissor_width = (uint32_t)(right - left);
    draw->scissor_height = (uint32_t)(top - bottom);
    return true;
}

static uint32_t colour_mask(void)
{
    uint32_t mask = 0;
    for (int i = 0; i < 4 && gl.draw_buffer != GL_NONE; i++)
        mask |= (uint32_t)gl.colour_mask[i] << i;
    return mask;
}

/* What the current state means for triangles. Returns false if nothing can come of them. */
static bool describe(enum primitive primitive, struct gpu_draw *draw, struct texture **texture)
{
    *draw = (struct gpu_draw){ .texture = -1 };
    *texture = gl.texture_2d ? gl_active_texture() : NULL;
    if (*texture)
        describe_texture(draw, *texture);
    if (!describe_scissor(draw))
        return false;

    draw->scale[0] = (float)gl.viewport[2] / 2;
    draw->scale[1] = -(float)gl.viewport[3] / 2;
    draw->scale[2] = (float)((gl.depth_range[1] - gl.depth_range[0]) / 2);
    draw->offset[0] = (float)gl.viewport[0] + draw->scale[0];
    draw->offset[1] = (float)(gl.height - gl.viewport[1]) + draw->scale[1];
    draw->offset[2] = (float)((gl.depth_range[1] + gl.depth_range[0]) / 2);

    if (gl.fog) {
        draw->has_fog = 1;
        memcpy(draw->fog_colour, gl.fog_colour, sizeof(draw->fog_colour));
    }
    draw->alpha_test = gl.alpha_test ? comparison(gl.alpha_function) : GPU_ALWAYS;
    if (draw->alpha_test != GPU_ALWAYS)
        draw->alpha_reference = gl.alpha_reference;
    draw->depth_test = gl.depth_test ? comparison(gl.depth_function) : GPU_ALWAYS;
    draw->writes_depth = gl.depth_test && gl.depth_mask;
    if (gl.offsets[primitive]) {
        draw->depth_slope = gl.offset_factor;
        draw->depth_units = gl.offset_units;
    }
    draw->source_factor = gl.blend ? factor(gl.blend_source) : GPU_ONE;
    draw->target_factor = gl.blend ? factor(gl.blend_target) : GPU_ZERO;
    draw->colour_mask = colour_mask();
    return draw->colour_mask != 0 || draw->writes_depth;
}

/* Collect vertices that are drawn in some way, together with the ones before if that is the same. */
static struct gpu_vertex *add_draw(struct gpu_draw *draw, struct texture *texture, int count)
{
    struct gpu_draw *last = gl.draw_count > 0 ? &gl.draws[gl.draw_count - 1] : NULL;
    if (last) {
        draw->first = last->first;
        draw->count = last->count;
    }
    if (!last || gl.draw_textures[gl.draw_count - 1] != texture ||
        memcmp(last, draw, sizeof(*draw)) != 0) {
        draw->first = (uint32_t)gl.batch_count;
        draw->count = 0;
        last = &gl.draws[gl.draw_count];
        *last = *draw;
        gl.draw_textures[gl.draw_count++] = texture;
        if (texture)
            texture->is_in_batch = true;
    }
    last->count += (uint32_t)count;
    gl.batch_count += count;
    return &gl.batch[gl.batch_count - count];
}

static void make_room(int count)
{
    if (gl.batch_count + count > GPU_MAX_VERTICES || gl.draw_count == GPU_MAX_DRAWS)
        gl_flush_batch();
}

struct gpu_vertex *gl_take_vertices(enum primitive primitive, int count)
{
    static bool is_pointless;
    make_room(count);
    if (gl.has_new_state || gl.primitive != primitive) {
        struct gpu_draw draw;
        struct texture *texture;
        is_pointless = !describe(primitive, &draw, &texture);
        gl.has_new_state = false;
        gl.primitive = primitive;
        if (!is_pointless)
            return add_draw(&draw, texture, count);
    }
    if (is_pointless)
        return NULL;
    gl.draws[gl.draw_count - 1].count += (uint32_t)count;
    gl.batch_count += count;
    return &gl.batch[gl.batch_count - count];
}

/* --- Functions ------------------------------------------------------------- */

void glClear(GLbitfield buffers)
{
    if (RECORD(OP_CLEAR, I(buffers)))
        return;
    REQUIRE_OUTSIDE();
    if (buffers & ~(GLbitfield)(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)) {
        gl_fail(GL_INVALID_VALUE);
        return;
    }
    /* This covers the whole image, at the depth that the new pixels should have. */
    struct gpu_draw draw = {
        .scale = { 1, 1, 0 },
        .offset = { 0, 0, (float)gl.clear_depth },
        .texture = -1,
        .alpha_test = GPU_ALWAYS,
        .depth_test = GPU_ALWAYS,
        .writes_depth = (buffers & GL_DEPTH_BUFFER_BIT) && gl.depth_mask,
        .source_factor = GPU_ONE,
        .target_factor = GPU_ZERO,
        .colour_mask = buffers & GL_COLOR_BUFFER_BIT ? colour_mask() : 0,
    };
    if ((!draw.colour_mask && !draw.writes_depth) || !describe_scissor(&draw))
        return;
    draw.scale[0] = draw.offset[0] = (float)gl.width / 2;
    draw.scale[1] = draw.offset[1] = (float)gl.height / 2;
    make_room(6);
    struct gpu_vertex *vertices = add_draw(&draw, NULL, 6);
    for (int i = 0; i < 6; i++) {
        static const int8_t corners[6][2] = { { -1, -1 }, { 1, -1 }, { -1, 1 },
                                              { -1, 1 }, { 1, -1 }, { 1, 1 } };
        vertices[i] = (struct gpu_vertex){
            .position = { corners[i][0], corners[i][1], 0, 1 },
            .texture = { 0, 0, 1 },
            .fog = 1,
        };
        memcpy(vertices[i].colour, gl.clear_colour, sizeof(gl.clear_colour));
    }
    gl.has_new_state = true;
}

void glReadPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type,
                  GLvoid *pixels)
{
    REQUIRE_OUTSIDE();
    if (width < 0 || height < 0) {
        gl_fail(GL_INVALID_VALUE);
        return;
    }
    const uint32_t *image = gl_image();
    if (width == 0 || height == 0 || !image)
        return;
    uint32_t *part = width <= INT32_MAX / 8 / height
                   ? malloc((size_t)width * (size_t)height * sizeof(*part)) : NULL;
    if (!part) {
        gl_fail(GL_OUT_OF_MEMORY);
        return;
    }
    /* What is outside of the image is black here. */
    memset(part, 0, (size_t)width * (size_t)height * sizeof(*part));
    for (int row = 0; row < height; row++) {
        int64_t source = gl.height - 1 - ((int64_t)y + row);
        if (source < 0 || source >= gl.height)
            continue;
        for (int column = 0; column < width; column++) {
            int64_t from = (int64_t)x + column;
            if (from >= 0 && from < gl.width)
                part[(size_t)row * (size_t)width + (size_t)column] =
                    image[(size_t)source * (size_t)gl.width + (size_t)from];
        }
    }
    if (!gl_pack_pixels(format, type, width, height, part, pixels))
        gl_fail(GL_INVALID_ENUM);
    free(part);
}
