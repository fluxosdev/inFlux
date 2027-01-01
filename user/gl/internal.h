#pragma once

#include <GL/gl.h>
#include <gl_context.h>
#include <math.h>

#include "abi/gpu.h"

/*
 * What the files of the library share. On its way to the image, a vertex goes through them like this:
 *
 *   vertex.c    collects it, along with its colour, normal and texture coordinates
 *   light.c     moves it to where the viewer sees it, and finds its colour
 *   assemble.c  makes triangles of it and others, also for lines and points
 *   batch.c     collects those, along with how they have to be drawn
 *   raster.c    draws them, or the graphics card does
 */

#define MAX_LIGHTS       8
#define MAX_LIST_NESTING 64
#define MODELVIEW_DEPTH  32
#define OTHER_DEPTH      4 /* of the other stacks of matrices */
#define MAX_POSITION     8192 /* for the viewport */
#define MAX_WIDTH        64   /* of points and lines */

/* All matrices are stored column by column. */
struct matrix_stack {
    float (*matrices)[16];
    int top, depth;
};

struct attributes {
    float position[4];
    float colour[4];
    float normal[3];
    float texture[4];
    bool edge; /* the line that starts here is one of the edges of a polygon */
};

/* One that light.c is done with. */
struct vertex {
    float position[4]; /* as in struct gpu_vertex */
    float colours[2][4]; /* seen from the front and the back */
    float texture[3];
    float fog;
    bool edge;
};

struct light {
    bool enabled;
    float ambient[4], diffuse[4], specular[4];
    float position[4], direction[3]; /* as the viewer sees them */
    float exponent, cutoff;
    float attenuation[3]; /* constant, linear and quadratic */
};

struct material {
    float ambient[4], diffuse[4], specular[4], emission[4];
    float shininess;
};

/* Something that has a number as its name. */
struct object {
    GLuint name;
    struct object *next;
};

#define BUCKETS 256

struct names {
    struct object *buckets[BUCKETS];
    GLuint last; /* a guess for the next free one */
};

struct texture {
    struct object object;
    GLenum format; /* one of the basic ones, such as GL_RGB */
    struct level {
        int width, height;
        uint32_t *colours; /* 0xAARRGGBB; or NULL */
    } levels[GPU_MAX_LEVELS];
    GLenum min_filter, mag_filter, wrap_s, wrap_t;
    float border[4], priority;

    int usable_levels;  /* the first ones that fit together */
    bool is_in_batch;   /* triangles that have not been drawn yet use it */
    int card_number;    /* or -1 */
    bool is_up_to_date; /* on the card */
};

struct array {
    bool enabled;
    int size;
    GLenum type;
    int stride;
    const uint8_t *data;
};

struct pixel_storage {
    int alignment, row_length, skip_rows, skip_pixels;
};

/* The kinds of things that triangles are made of, as each has its own switch for glPolygonOffset. */
enum primitive {
    PRIMITIVE_POINT, /* of a polygon */
    PRIMITIVE_LINE,
    PRIMITIVE_FILL,
    PRIMITIVE_PLAIN, /* points and lines that are not from a polygon */
    PRIMITIVES,
};

#define NOT_DRAWING 0xFFFFu /* instead of a mode of glBegin */

struct gl {
    bool is_started;
    GLenum error;

    /* The image. */
    int width, height; /* or 0 if there is none */
    uint32_t *colours; /* from the top */
    uint32_t *depths;  /* 24 bits; only for raster.c */
    bool is_read;      /* the colours are those that the card has now */
    int card;          /* the file, or -1 */
    bool has_card_failed;
    char renderer[80];

    /* Vertices. */
    GLenum mode; /* of glBegin */
    struct attributes current;
    struct vertex *vertices;
    int vertex_count, vertex_room;
    struct array vertex_array, normal_array, colour_array, texture_array;

    /* Matrices. */
    GLenum matrix_mode;
    struct matrix_stack modelview, projection, texture_matrix;
    bool has_new_matrices;
    /* What follows from them. */
    float combined[16], normal_matrix[9];
    bool has_texture_matrix;
    int viewport[4];
    double depth_range[2];

    /* Lighting. */
    bool lighting, color_material, normalize, rescale_normal;
    struct light lights[MAX_LIGHTS];
    struct material materials[2];
    float light_model_ambient[4];
    bool is_viewer_local, is_two_sided;
    GLenum color_material_face, color_material_mode;
    GLenum shade_model;

    /* Fog. */
    bool fog;
    GLenum fog_mode;
    float fog_density, fog_start, fog_end, fog_colour[4], fog_index;

    /* Textures. */
    bool texture_2d;
    struct names textures;
    struct texture unnamed; /* number 0 */
    struct texture *texture;
    GLenum environment;
    float environment_colour[4];
    struct pixel_storage pack, unpack;

    /* How to draw. */
    float point_size, line_width;
    GLenum polygon_modes[2];
    bool offsets[PRIMITIVES]; /* whether glPolygonOffset has an effect */
    float offset_factor, offset_units;
    bool cull_face;
    GLenum culled_face, front_face;
    bool scissor_test;
    int scissor[4];
    bool alpha_test;
    GLenum alpha_function;
    float alpha_reference;
    bool depth_test, depth_mask;
    GLenum depth_function;
    bool blend;
    GLenum blend_source, blend_target;
    bool colour_mask[4];
    float clear_colour[4];
    double clear_depth;
    GLenum draw_buffer, read_buffer;
    bool dither, point_smooth, line_smooth, polygon_smooth; /* have no effect */

    /* Lists. */
    struct names lists;
    GLuint list_base;
    int list_nesting;
    struct list *recording; /* the one that is being defined, or NULL */
    GLenum list_mode;

    /* What has not been drawn yet. If the state that this depends on has changed since the last
     * triangle, `has_new_state` is set. */
    bool has_new_state;
    enum primitive primitive;
    struct gpu_vertex *batch;
    struct gpu_draw *draws;
    struct texture **draw_textures;
    int batch_count, draw_count;
};

extern struct gl gl;

/* --- context.c ------------------------------------------------------------- */

/* Remember an error, unless there already is one. */
void gl_fail(GLenum error);

/* Whether this is between glBegin and glEnd, which is an error for most functions. */
bool gl_is_inside(void);

/* The card does not work any more, so do without it. */
void gl_lose_card(void);

#define REQUIRE_OUTSIDE() \
    do { \
        if (gl_is_inside()) \
            return; \
    } while (0)

/* --- names in context.c ---------------------------------------------------- */

struct object *gl_find(const struct names *names, GLuint name);
void gl_insert(struct names *names, struct object *object);
void gl_take_out(struct names *names, struct object *object);
/* Find the first of `count` free names in a row, or 0. */
GLuint gl_free_names(struct names *names, GLuint count);

/* --- matrix.c -------------------------------------------------------------- */

/* Calculate what follows from the matrices, if they have changed. */
void gl_update_matrices(void);
void gl_init_matrices(void);

static inline float dot(const float *a, const float *b)
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

/* result = matrix * vector, with four elements each */
static inline void transform(const float matrix[16], const float vector[4], float result[4])
{
    for (int i = 0; i < 4; i++)
        result[i] = matrix[i] * vector[0] + matrix[4 + i] * vector[1] + matrix[8 + i] * vector[2] +
                    matrix[12 + i] * vector[3];
}

/* --- light.c --------------------------------------------------------------- */

void gl_init_lights(void);
void gl_process_vertex(const struct attributes *input, struct vertex *output);
/* With glColorMaterial, a colour belongs to the material from then on. */
void gl_track_colour(void);

/* --- vertex.c -------------------------------------------------------------- */

void gl_set_colour(const float colour[4]);
void gl_set_normal(const float normal[3]);
void gl_set_texture(const float texture[4]);
void gl_add_vertex(const float position[4]);

/* --- assemble.c ------------------------------------------------------------ */

/* Draw what vertices mean in a mode of glBegin. With indices, those are the vertices to use. */
void gl_assemble(GLenum mode, const struct vertex *vertices, const uint32_t *indices, int count);

/* --- texture.c ------------------------------------------------------------- */

/* The texture to use for drawing, or NULL. */
struct texture *gl_active_texture(void);
void gl_init_texture(struct texture *texture, GLuint name);
void gl_free_textures(void);

/* Get a texture onto the card, and return its number, or -1 if there is no room even without all
 * others. */
int gl_upload_texture(struct texture *texture);

/* The card does not have any textures any more. */
void gl_forget_uploads(void);

/* Convert between pixels in memory and 0xAARRGGBB. Both return false for unknown formats. */
bool gl_unpack_pixels(GLenum format, GLenum type, int width, int height, const void *pixels,
                      uint32_t *colours);
bool gl_pack_pixels(GLenum format, GLenum type, int width, int height, const uint32_t *colours,
                    void *pixels);

/* What glTexImage2D and glTexSubImage2D do after converting the pixels, which can be NULL for the
 * first one. The basic format is not checked. */
void gl_set_image(int level, GLenum format, int width, int height, const uint32_t *colours);
void gl_change_image(int level, int x, int y, int width, int height, const uint32_t *colours);

/* --- batch.c --------------------------------------------------------------- */

/* Get room for the vertices of some triangles, which are drawn according to the current state.
 * Returns NULL if there is no point in that. */
struct gpu_vertex *gl_take_vertices(enum primitive primitive, int count);

/* Draw what has been collected. */
void gl_flush_batch(void);

int gl_init_batch(void);
void gl_free_batch(void);

/* --- raster.c -------------------------------------------------------------- */

void gl_rasterize(const struct gpu_draw *draw, const struct texture *texture,
                  const struct gpu_vertex *vertices);

/* --- list.c ---------------------------------------------------------------- */

enum operation {
    OP_BEGIN,
    OP_END,
    OP_VERTEX,
    OP_NORMAL,
    OP_COLOUR,
    OP_TEXTURE,
    OP_EDGE,
    OP_MATRIX_MODE,
    OP_LOAD_MATRIX,
    OP_MULTIPLY_MATRIX,
    OP_PUSH_MATRIX,
    OP_POP_MATRIX,
    OP_VIEWPORT,
    OP_DEPTH_RANGE,
    OP_LIGHT,
    OP_LIGHT_MODEL,
    OP_MATERIAL,
    OP_COLOR_MATERIAL,
    OP_SHADE_MODEL,
    OP_BIND_TEXTURE,
    OP_TEXTURE_IMAGE,
    OP_TEXTURE_PART,
    OP_TEXTURE_PARAMETER,
    OP_ENVIRONMENT,
    OP_FOG,
    OP_CLEAR,
    OP_CLEAR_COLOUR,
    OP_CLEAR_DEPTH,
    OP_COLOUR_MASK,
    OP_DEPTH_MASK,
    OP_DEPTH_FUNCTION,
    OP_ALPHA_FUNCTION,
    OP_BLEND_FUNCTION,
    OP_SCISSOR,
    OP_DRAW_BUFFER,
    OP_READ_BUFFER,
    OP_POINT_SIZE,
    OP_LINE_WIDTH,
    OP_POLYGON_MODE,
    OP_POLYGON_OFFSET,
    OP_CULL_FACE,
    OP_FRONT_FACE,
    OP_HINT,
    OP_CALL_LIST,
    OP_CALL_FROM_BASE,
    OP_LIST_BASE,
    OP_ENABLE,
    OP_DISABLE,
};

union word {
    float f;
    int32_t i;
    uint32_t u;
};

/* Add an operation to the list that is being defined, along with more data after its words. Returns
 * whether that is all that has to be done with it. */
bool gl_record(enum operation operation, const union word *words, int count,
               const void *data, size_t size);

/* The same for one without more data, only if there is such a list. The words are { .f = ... } for
 * a float and so on. */
#define RECORD(operation, ...) \
    (gl.recording && \
     gl_record(operation, (const union word[]){ __VA_ARGS__ }, \
               (int)(sizeof((const union word[]){ __VA_ARGS__ }) / sizeof(union word)), NULL, 0))
#define F(value) { .f = (float)(value) }
#define I(value) { .i = (int32_t)(value) }

void gl_free_lists(void);
GLuint gl_recorded_list(void); /* the name of the list that is being defined, or 0 */
