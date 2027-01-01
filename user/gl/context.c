#include "internal.h"

/* The start and the end, errors, and everything for looking at the state. */

struct gl gl = { .card = -1, .mode = NOT_DRAWING };

/* start.asm */
int64_t system_call(uint64_t number, uint64_t a, uint64_t b, uint64_t c, uint64_t d);

/* --- Errors ---------------------------------------------------------------- */

void gl_fail(GLenum error)
{
    if (gl.error == GL_NO_ERROR)
        gl.error = error;
}

GLenum glGetError(void)
{
    if (gl_is_inside())
        return GL_NO_ERROR;
    GLenum error = gl.error;
    gl.error = GL_NO_ERROR;
    return error;
}

bool gl_is_inside(void)
{
    if (gl.mode == NOT_DRAWING)
        return false;
    gl_fail(GL_INVALID_OPERATION);
    return true;
}

/* --- Names ----------------------------------------------------------------- */

struct object *gl_find(const struct names *names, GLuint name)
{
    struct object *object = names->buckets[name % BUCKETS];
    while (object && object->name != name)
        object = object->next;
    return object;
}

void gl_insert(struct names *names, struct object *object)
{
    struct object **bucket = &names->buckets[object->name % BUCKETS];
    object->next = *bucket;
    *bucket = object;
}

void gl_take_out(struct names *names, struct object *object)
{
    struct object **link = &names->buckets[object->name % BUCKETS];
    while (*link != object)
        link = &(*link)->next;
    *link = object->next;
}

GLuint gl_free_names(struct names *names, GLuint count)
{
    GLuint first = names->last + 1, found = 0;
    /* The last guess is nearly always right. If it is not, look for others from the start. */
    if (first == 0 || first > 0x7FFFFFFF - count)
        first = 1;
    for (GLuint name = first; found < count; name++) {
        if (name > 0x7FFFFFFF)
            return 0;
        if (gl_find(names, name)) {
            first = name + 1;
            found = 0;
        } else {
            found++;
        }
    }
    names->last = first + count - 1;
    return first;
}

/* --- Start and end --------------------------------------------------------- */

static void init_state(void)
{
    gl_init_matrices();
    gl_init_lights();
    gl_init_texture(&gl.unnamed, 0);
    gl.texture = &gl.unnamed;
    gl.mode = NOT_DRAWING;
    gl.current = (struct attributes){
        .colour = { 1, 1, 1, 1 },
        .normal = { 0, 0, 1 },
        .texture = { 0, 0, 0, 1 },
        .edge = true,
    };
    gl.vertex_array = (struct array){ .size = 4, .type = GL_FLOAT };
    gl.normal_array = (struct array){ .size = 3, .type = GL_FLOAT };
    gl.colour_array = (struct array){ .size = 4, .type = GL_FLOAT };
    gl.texture_array = (struct array){ .size = 4, .type = GL_FLOAT };
    gl.fog_mode = GL_EXP;
    gl.fog_density = 1;
    gl.fog_end = 1;
    gl.environment = GL_MODULATE;
    gl.pack.alignment = gl.unpack.alignment = 4;
    gl.point_size = gl.line_width = 1;
    gl.polygon_modes[0] = gl.polygon_modes[1] = GL_FILL;
    gl.culled_face = GL_BACK;
    gl.front_face = GL_CCW;
    gl.alpha_function = GL_ALWAYS;
    gl.depth_mask = true;
    gl.depth_function = GL_LESS;
    gl.blend_source = GL_ONE;
    gl.blend_target = GL_ZERO;
    for (int i = 0; i < 4; i++)
        gl.colour_mask[i] = true;
    gl.clear_depth = 1;
    gl.draw_buffer = gl.read_buffer = GL_BACK;
    gl.dither = true;
    gl.list_mode = GL_COMPILE;
    gl.has_new_state = true;
}

int gl_start(int width, int height, enum gl_renderer renderer)
{
    if (gl.is_started)
        gl_stop();
    if (renderer != GL_PROCESSOR) {
        struct gpu_info info;
        int card = (int)system_call(SYS_GPU_OPEN, (uint64_t)&info, 0, 0, 0);
        if (card < 0 && renderer == GL_CARD)
            return card;
        if (card >= 0) {
            gl.card = card;
            snprintf(gl.renderer, sizeof(gl.renderer), "%s", info.name);
        }
    }
    if (gl.card < 0)
        snprintf(gl.renderer, sizeof(gl.renderer), "Processor");
    gl.is_started = true;
    init_state();
    int error = gl_init_batch();
    if (error == 0)
        error = gl_resize(width, height);
    if (error == 0 && renderer == GL_CARD && gl.card < 0)
        error = -EIO; /* it has just failed, and nothing else will do */
    if (error != 0) {
        gl_stop();
        return error;
    }
    gl.viewport[2] = gl.scissor[2] = width;
    gl.viewport[3] = gl.scissor[3] = height;
    return 0;
}

int gl_resize(int width, int height)
{
    if (width < 1 || height < 1 || width > GPU_MAX_SIZE || height > GPU_MAX_SIZE)
        return -EINVAL;
    gl_flush_batch();
    free(gl.colours);
    free(gl.depths);
    gl.width = gl.height = 0;
    gl.depths = NULL;
    gl.has_new_state = true;
    size_t size = (size_t)width * (size_t)height * sizeof(uint32_t);
    gl.colours = malloc(size);
    if (!gl.colours)
        return -ENOMEM;
    memset(gl.colours, 0, size);
    if (gl.card >= 0) {
        int error = (int)system_call(SYS_GPU_RESIZE, (uint64_t)gl.card, (uint64_t)width,
                                     (uint64_t)height, 0);
        if (error == -EIO) {
            gl_lose_card();
            return gl_resize(width, height);
        }
        if (error != 0)
            return error;
    } else {
        gl.depths = malloc(size);
        if (!gl.depths)
            return -ENOMEM;
        memset(gl.depths, 0, size);
    }
    gl.width = width;
    gl.height = height;
    gl.is_read = false;
    return 0;
}

const uint32_t *gl_image(void)
{
    gl_flush_batch();
    if (gl.width == 0)
        return NULL;
    if (gl.card >= 0 && !gl.is_read) {
        int error = (int)system_call(SYS_GPU_READ, (uint64_t)gl.card, (uint64_t)gl.colours, 0, 0);
        if (error != 0)
            gl_lose_card();
        gl.is_read = true;
    }
    return gl.width > 0 ? gl.colours : NULL;
}

void gl_lose_card(void)
{
    int width = gl.width, height = gl.height;
    gl_forget_uploads();
    close(gl.card);
    gl.card = -1;
    gl.has_card_failed = true;
    snprintf(gl.renderer, sizeof(gl.renderer), "Processor");
    gl.batch_count = gl.draw_count = 0;
    if (width > 0)
        gl_resize(width, height);
}

bool gl_card_failed(void)
{
    return gl.has_card_failed;
}

void gl_stop(void)
{
    if (!gl.is_started)
        return;
    gl.batch_count = gl.draw_count = 0;
    gl_free_lists();
    gl_forget_uploads();
    gl_free_textures();
    gl_free_batch();
    free(gl.vertices);
    free(gl.colours);
    free(gl.depths);
    if (gl.card >= 0)
        close(gl.card);
    gl = (struct gl){ .card = -1, .mode = NOT_DRAWING };
}

void glFlush(void)
{
    REQUIRE_OUTSIDE();
    gl_flush_batch();
}

void glFinish(void)
{
    REQUIRE_OUTSIDE();
    gl_flush_batch();
}

/* --- Switches -------------------------------------------------------------- */

static bool *find_switch(GLenum capability)
{
    if (capability >= GL_LIGHT0 && capability < GL_LIGHT0 + MAX_LIGHTS)
        return &gl.lights[capability - GL_LIGHT0].enabled;
    switch (capability) {
    case GL_ALPHA_TEST: return &gl.alpha_test;
    case GL_BLEND: return &gl.blend;
    case GL_COLOR_MATERIAL: return &gl.color_material;
    case GL_CULL_FACE: return &gl.cull_face;
    case GL_DEPTH_TEST: return &gl.depth_test;
    case GL_DITHER: return &gl.dither;
    case GL_FOG: return &gl.fog;
    case GL_LIGHTING: return &gl.lighting;
    case GL_LINE_SMOOTH: return &gl.line_smooth;
    case GL_NORMALIZE: return &gl.normalize;
    case GL_POINT_SMOOTH: return &gl.point_smooth;
    case GL_POLYGON_OFFSET_FILL: return &gl.offsets[PRIMITIVE_FILL];
    case GL_POLYGON_OFFSET_LINE: return &gl.offsets[PRIMITIVE_LINE];
    case GL_POLYGON_OFFSET_POINT: return &gl.offsets[PRIMITIVE_POINT];
    case GL_POLYGON_SMOOTH: return &gl.polygon_smooth;
    case GL_RESCALE_NORMAL: return &gl.rescale_normal;
    case GL_SCISSOR_TEST: return &gl.scissor_test;
    case GL_TEXTURE_2D: return &gl.texture_2d;
    default: return NULL;
    }
}

static void set_switch(GLenum capability, bool value)
{
    REQUIRE_OUTSIDE();
    bool *found = find_switch(capability);
    if (!found) {
        gl_fail(GL_INVALID_ENUM);
        return;
    }
    if (*found == value)
        return;
    *found = value;
    gl.has_new_state = true;
    if (found == &gl.color_material)
        gl_track_colour();
    if (found == &gl.normalize || found == &gl.rescale_normal)
        gl.has_new_matrices = true; /* the one for normals depends on these */
}

void glEnable(GLenum capability)
{
    if (RECORD(OP_ENABLE, I(capability)))
        return;
    set_switch(capability, true);
}

void glDisable(GLenum capability)
{
    if (RECORD(OP_DISABLE, I(capability)))
        return;
    set_switch(capability, false);
}

static struct array *find_array(GLenum name)
{
    switch (name) {
    case GL_VERTEX_ARRAY: return &gl.vertex_array;
    case GL_NORMAL_ARRAY: return &gl.normal_array;
    case GL_COLOR_ARRAY: return &gl.colour_array;
    case GL_TEXTURE_COORD_ARRAY: return &gl.texture_array;
    default: return NULL;
    }
}

static void switch_array(GLenum name, bool enabled)
{
    REQUIRE_OUTSIDE();
    struct array *array = find_array(name);
    if (array)
        array->enabled = enabled;
    else
        gl_fail(GL_INVALID_ENUM);
}

void glEnableClientState(GLenum array)
{
    switch_array(array, true);
}

void glDisableClientState(GLenum array)
{
    switch_array(array, false);
}

GLboolean glIsEnabled(GLenum capability)
{
    if (gl_is_inside())
        return GL_FALSE;
    const struct array *array = find_array(capability);
    if (array)
        return array->enabled;
    const bool *found = find_switch(capability);
    if (found)
        return *found;
    gl_fail(GL_INVALID_ENUM);
    return GL_FALSE;
}

/* --- Looking at the state -------------------------------------------------- */

struct values {
    double v[16];
    int count;
    bool is_colour; /* from 0 to 1, or a part of a normal, which is all of the range of an integer */
};

static void take(struct values *values, const float *source, int count)
{
    values->count = count;
    for (int i = 0; i < count; i++)
        values->v[i] = source[i];
}

static void take_colour(struct values *values, const float *source)
{
    take(values, source, 4);
    values->is_colour = true;
}

static void take_integers(struct values *values, const int *source, int count)
{
    values->count = count;
    for (int i = 0; i < count; i++)
        values->v[i] = source[i];
}

static bool get(GLenum name, struct values *values)
{
    *values = (struct values){ .count = 1 };
    double *v = values->v;
    const bool *found = find_switch(name);
    const struct array *array = find_array(name);
    if (found || array) {
        v[0] = found ? *found : array->enabled;
        return true;
    }
    switch (name) {
    case GL_CURRENT_COLOR: take_colour(values, gl.current.colour); break;
    case GL_CURRENT_NORMAL:
        take(values, gl.current.normal, 3);
        values->is_colour = true;
        break;
    case GL_CURRENT_TEXTURE_COORDS: take(values, gl.current.texture, 4); break;
    case GL_EDGE_FLAG: v[0] = gl.current.edge; break;
    case GL_POINT_SIZE: v[0] = gl.point_size; break;
    case GL_LINE_WIDTH: v[0] = gl.line_width; break;
    case GL_POLYGON_MODE:
        v[0] = gl.polygon_modes[0];
        v[1] = gl.polygon_modes[1];
        values->count = 2;
        break;
    case GL_CULL_FACE_MODE: v[0] = gl.culled_face; break;
    case GL_FRONT_FACE: v[0] = gl.front_face; break;
    case GL_POLYGON_OFFSET_FACTOR: v[0] = gl.offset_factor; break;
    case GL_POLYGON_OFFSET_UNITS: v[0] = gl.offset_units; break;
    case GL_LIGHT_MODEL_LOCAL_VIEWER: v[0] = gl.is_viewer_local; break;
    case GL_LIGHT_MODEL_TWO_SIDE: v[0] = gl.is_two_sided; break;
    case GL_LIGHT_MODEL_AMBIENT: take_colour(values, gl.light_model_ambient); break;
    case GL_SHADE_MODEL: v[0] = gl.shade_model; break;
    case GL_COLOR_MATERIAL_FACE: v[0] = gl.color_material_face; break;
    case GL_COLOR_MATERIAL_PARAMETER: v[0] = gl.color_material_mode; break;
    case GL_FOG_DENSITY: v[0] = gl.fog_density; break;
    case GL_FOG_START: v[0] = gl.fog_start; break;
    case GL_FOG_END: v[0] = gl.fog_end; break;
    case GL_FOG_MODE: v[0] = gl.fog_mode; break;
    case GL_FOG_INDEX: v[0] = gl.fog_index; break;
    case GL_FOG_COLOR: take_colour(values, gl.fog_colour); break;
    case GL_DEPTH_RANGE:
        v[0] = gl.depth_range[0];
        v[1] = gl.depth_range[1];
        values->count = 2;
        values->is_colour = true;
        break;
    case GL_DEPTH_WRITEMASK: v[0] = gl.depth_mask; break;
    case GL_DEPTH_CLEAR_VALUE:
        v[0] = gl.clear_depth;
        values->is_colour = true;
        break;
    case GL_DEPTH_FUNC: v[0] = gl.depth_function; break;
    case GL_MATRIX_MODE: v[0] = gl.matrix_mode; break;
    case GL_VIEWPORT: take_integers(values, gl.viewport, 4); break;
    case GL_MODELVIEW_STACK_DEPTH: v[0] = gl.modelview.top + 1; break;
    case GL_PROJECTION_STACK_DEPTH: v[0] = gl.projection.top + 1; break;
    case GL_TEXTURE_STACK_DEPTH: v[0] = gl.texture_matrix.top + 1; break;
    case GL_MODELVIEW_MATRIX: take(values, gl.modelview.matrices[gl.modelview.top], 16); break;
    case GL_PROJECTION_MATRIX: take(values, gl.projection.matrices[gl.projection.top], 16); break;
    case GL_TEXTURE_MATRIX:
        take(values, gl.texture_matrix.matrices[gl.texture_matrix.top], 16);
        break;
    case GL_ALPHA_TEST_FUNC: v[0] = gl.alpha_function; break;
    case GL_ALPHA_TEST_REF:
        v[0] = gl.alpha_reference;
        values->is_colour = true;
        break;
    case GL_BLEND_SRC: v[0] = gl.blend_source; break;
    case GL_BLEND_DST: v[0] = gl.blend_target; break;
    case GL_DRAW_BUFFER: v[0] = gl.draw_buffer; break;
    case GL_READ_BUFFER: v[0] = gl.read_buffer; break;
    case GL_SCISSOR_BOX: take_integers(values, gl.scissor, 4); break;
    case GL_COLOR_CLEAR_VALUE: take_colour(values, gl.clear_colour); break;
    case GL_COLOR_WRITEMASK:
        for (int i = 0; i < 4; i++)
            v[i] = gl.colour_mask[i];
        values->count = 4;
        break;
    case GL_DOUBLEBUFFER: v[0] = 1; break;
    case GL_RED_BITS:
    case GL_GREEN_BITS:
    case GL_BLUE_BITS:
    case GL_ALPHA_BITS: v[0] = 8; break;
    case GL_DEPTH_BITS: v[0] = 24; break;
    case GL_STENCIL_BITS: v[0] = 0; break;
    case GL_TEXTURE_BINDING_2D: v[0] = gl.texture->object.name; break;
    case GL_UNPACK_ALIGNMENT: v[0] = gl.unpack.alignment; break;
    case GL_UNPACK_ROW_LENGTH: v[0] = gl.unpack.row_length; break;
    case GL_UNPACK_SKIP_ROWS: v[0] = gl.unpack.skip_rows; break;
    case GL_UNPACK_SKIP_PIXELS: v[0] = gl.unpack.skip_pixels; break;
    case GL_PACK_ALIGNMENT: v[0] = gl.pack.alignment; break;
    case GL_PACK_ROW_LENGTH: v[0] = gl.pack.row_length; break;
    case GL_PACK_SKIP_ROWS: v[0] = gl.pack.skip_rows; break;
    case GL_PACK_SKIP_PIXELS: v[0] = gl.pack.skip_pixels; break;
    case GL_LIST_BASE: v[0] = gl.list_base; break;
    case GL_LIST_INDEX: v[0] = gl_recorded_list(); break;
    case GL_LIST_MODE: v[0] = gl.recording ? gl.list_mode : 0; break;
    case GL_MAX_LIST_NESTING: v[0] = MAX_LIST_NESTING; break;
    case GL_MAX_LIGHTS: v[0] = MAX_LIGHTS; break;
    case GL_MAX_TEXTURE_SIZE: v[0] = GPU_MAX_TEXTURE_SIZE; break;
    case GL_MAX_MODELVIEW_STACK_DEPTH: v[0] = MODELVIEW_DEPTH; break;
    case GL_MAX_PROJECTION_STACK_DEPTH:
    case GL_MAX_TEXTURE_STACK_DEPTH: v[0] = OTHER_DEPTH; break;
    case GL_MAX_VIEWPORT_DIMS:
        v[0] = v[1] = GPU_MAX_SIZE;
        values->count = 2;
        break;
    default:
        gl_fail(GL_INVALID_ENUM);
        return false;
    }
    return true;
}

void glGetBooleanv(GLenum name, GLboolean *result)
{
    struct values values;
    if (gl_is_inside() || !get(name, &values))
        return;
    for (int i = 0; i < values.count; i++)
        result[i] = values.v[i] != 0;
}

void glGetIntegerv(GLenum name, GLint *result)
{
    struct values values;
    if (gl_is_inside() || !get(name, &values))
        return;
    for (int i = 0; i < values.count; i++) {
        double value = values.v[i];
        if (values.is_colour)
            value = (value < -1 ? -1 : value > 1 ? 1 : value) * 0x7FFFFFFF;
        result[i] = (GLint)floor(value + 0.5);
    }
}

void glGetFloatv(GLenum name, GLfloat *result)
{
    struct values values;
    if (gl_is_inside() || !get(name, &values))
        return;
    for (int i = 0; i < values.count; i++)
        result[i] = (GLfloat)values.v[i];
}

void glGetDoublev(GLenum name, GLdouble *result)
{
    struct values values;
    if (gl_is_inside() || !get(name, &values))
        return;
    for (int i = 0; i < values.count; i++)
        result[i] = values.v[i];
}

const GLubyte *glGetString(GLenum name)
{
    if (gl_is_inside())
        return NULL;
    switch (name) {
    case GL_VENDOR: return (const GLubyte *)"inFlux";
    case GL_RENDERER: return (const GLubyte *)gl.renderer;
    case GL_VERSION: return (const GLubyte *)"1.1 inFlux";
    case GL_EXTENSIONS: return (const GLubyte *)"GL_EXT_bgra GL_EXT_texture_edge_clamp";
    default:
        gl_fail(GL_INVALID_ENUM);
        return NULL;
    }
}
