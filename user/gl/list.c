#include "internal.h"

/*
 * Lists keep operations for later. They are in one block of memory, one after the other: the
 * operation, the sizes of what follows, its words, and other data, which only images have.
 */

struct list {
    struct object object;
    uint8_t *data;
    size_t size, room;
};

struct entry {
    uint32_t operation, word_count;
    size_t data_size;
};

/* Everything starts at a multiple of 8. */
static size_t round_up(size_t size)
{
    return (size + 7) & ~(size_t)7;
}

static void free_list(struct list *list)
{
    free(list->data);
    free(list);
}

void gl_free_lists(void)
{
    if (gl.recording)
        free_list(gl.recording);
    for (int i = 0; i < BUCKETS; i++) {
        for (struct object *object = gl.lists.buckets[i], *next; object; object = next) {
            next = object->next;
            free_list((struct list *)object);
        }
    }
}

GLuint gl_recorded_list(void)
{
    return gl.recording ? gl.recording->object.name : 0;
}

bool gl_record(enum operation operation, const union word *words, int count, const void *data,
               size_t size)
{
    struct list *list = gl.recording;
    size_t words_size = round_up((size_t)count * sizeof(*words));
    size_t total = sizeof(struct entry) + words_size + round_up(size);
    if (total > list->room - list->size) {
        size_t room = list->room ? list->room * 2 : 1024;
        while (room - list->size < total)
            room *= 2;
        uint8_t *moved = malloc(room);
        if (!moved) {
            gl_fail(GL_OUT_OF_MEMORY);
            return gl.list_mode == GL_COMPILE;
        }
        memcpy(moved, list->data, list->size);
        free(list->data);
        list->data = moved;
        list->room = room;
    }
    uint8_t *place = list->data + list->size;
    *(struct entry *)place = (struct entry){ operation, (uint32_t)count, size };
    memcpy(place + sizeof(struct entry), words, (size_t)count * sizeof(*words));
    if (size > 0)
        memcpy(place + sizeof(struct entry) + words_size, data, size);
    list->size += total;
    return gl.list_mode == GL_COMPILE;
}

static void run(enum operation operation, const union word *w, const void *data)
{
    /* Those with numbers of variable meaning start with the names for them. */
    const float *values = &w[2].f;
    switch (operation) {
    case OP_BEGIN: glBegin(w[0].u); break;
    case OP_END: glEnd(); break;
    case OP_VERTEX: gl_add_vertex(&w[0].f); break;
    case OP_NORMAL: gl_set_normal(&w[0].f); break;
    case OP_COLOUR: gl_set_colour(&w[0].f); break;
    case OP_TEXTURE: gl_set_texture(&w[0].f); break;
    case OP_EDGE: glEdgeFlag((GLboolean)w[0].u); break;
    case OP_MATRIX_MODE: glMatrixMode(w[0].u); break;
    case OP_LOAD_MATRIX: glLoadMatrixf(&w[0].f); break;
    case OP_MULTIPLY_MATRIX: glMultMatrixf(&w[0].f); break;
    case OP_PUSH_MATRIX: glPushMatrix(); break;
    case OP_POP_MATRIX: glPopMatrix(); break;
    case OP_VIEWPORT: glViewport(w[0].i, w[1].i, w[2].i, w[3].i); break;
    case OP_DEPTH_RANGE: glDepthRange(w[0].f, w[1].f); break;
    case OP_LIGHT: glLightfv(w[0].u, w[1].u, values); break;
    case OP_LIGHT_MODEL: glLightModelfv(w[0].u, &w[1].f); break;
    case OP_MATERIAL: glMaterialfv(w[0].u, w[1].u, values); break;
    case OP_COLOR_MATERIAL: glColorMaterial(w[0].u, w[1].u); break;
    case OP_SHADE_MODEL: glShadeModel(w[0].u); break;
    case OP_BIND_TEXTURE: glBindTexture(w[0].u, w[1].u); break;
    case OP_TEXTURE_IMAGE:
        if (!gl_is_inside())
            gl_set_image(w[0].i, w[1].u, w[2].i, w[3].i, w[4].i ? data : NULL);
        break;
    case OP_TEXTURE_PART:
        if (!gl_is_inside())
            gl_change_image(w[0].i, w[1].i, w[2].i, w[3].i, w[4].i, data);
        break;
    case OP_TEXTURE_PARAMETER: glTexParameterfv(w[0].u, w[1].u, values); break;
    case OP_ENVIRONMENT: glTexEnvfv(w[0].u, w[1].u, values); break;
    case OP_FOG: glFogfv(w[0].u, &w[1].f); break;
    case OP_CLEAR: glClear(w[0].u); break;
    case OP_CLEAR_COLOUR: glClearColor(w[0].f, w[1].f, w[2].f, w[3].f); break;
    case OP_CLEAR_DEPTH: glClearDepth(w[0].f); break;
    case OP_COLOUR_MASK:
        glColorMask(w[0].u != 0, w[1].u != 0, w[2].u != 0, w[3].u != 0);
        break;
    case OP_DEPTH_MASK: glDepthMask(w[0].u != 0); break;
    case OP_DEPTH_FUNCTION: glDepthFunc(w[0].u); break;
    case OP_ALPHA_FUNCTION: glAlphaFunc(w[0].u, w[1].f); break;
    case OP_BLEND_FUNCTION: glBlendFunc(w[0].u, w[1].u); break;
    case OP_SCISSOR: glScissor(w[0].i, w[1].i, w[2].i, w[3].i); break;
    case OP_DRAW_BUFFER: glDrawBuffer(w[0].u); break;
    case OP_READ_BUFFER: glReadBuffer(w[0].u); break;
    case OP_POINT_SIZE: glPointSize(w[0].f); break;
    case OP_LINE_WIDTH: glLineWidth(w[0].f); break;
    case OP_POLYGON_MODE: glPolygonMode(w[0].u, w[1].u); break;
    case OP_POLYGON_OFFSET: glPolygonOffset(w[0].f, w[1].f); break;
    case OP_CULL_FACE: glCullFace(w[0].u); break;
    case OP_FRONT_FACE: glFrontFace(w[0].u); break;
    case OP_HINT: glHint(w[0].u, w[1].u); break;
    case OP_CALL_LIST: glCallList(w[0].u); break;
    case OP_CALL_FROM_BASE: glCallList(gl.list_base + w[0].u); break;
    case OP_LIST_BASE: glListBase(w[0].u); break;
    case OP_ENABLE: glEnable(w[0].u); break;
    case OP_DISABLE: glDisable(w[0].u); break;
    }
}

/* --- Functions ------------------------------------------------------------- */

void glNewList(GLuint name, GLenum mode)
{
    REQUIRE_OUTSIDE();
    if (name == 0) {
        gl_fail(GL_INVALID_VALUE);
        return;
    }
    if (mode != GL_COMPILE && mode != GL_COMPILE_AND_EXECUTE) {
        gl_fail(GL_INVALID_ENUM);
        return;
    }
    if (gl.recording) {
        gl_fail(GL_INVALID_OPERATION);
        return;
    }
    struct list *list = malloc(sizeof(*list));
    if (!list) {
        gl_fail(GL_OUT_OF_MEMORY);
        return;
    }
    *list = (struct list){ .object = { .name = name } };
    gl.recording = list;
    gl.list_mode = mode;
}

void glEndList(void)
{
    REQUIRE_OUTSIDE();
    struct list *list = gl.recording;
    if (!list) {
        gl_fail(GL_INVALID_OPERATION);
        return;
    }
    gl.recording = NULL;
    struct object *old = gl_find(&gl.lists, list->object.name);
    if (old) {
        gl_take_out(&gl.lists, old);
        free_list((struct list *)old);
    }
    gl_insert(&gl.lists, &list->object);
}

static void call_list(GLuint name)
{
    const struct list *list = (const struct list *)gl_find(&gl.lists, name);
    if (!list || gl.list_nesting == MAX_LIST_NESTING)
        return;
    gl.list_nesting++;
    /* What it does is not recorded, as calling it already is. */
    struct list *recording = gl.recording;
    gl.recording = NULL;
    for (size_t position = 0; position < list->size;) {
        const struct entry *entry = (const struct entry *)(list->data + position);
        const union word *words = (const union word *)(entry + 1);
        size_t words_size = round_up(entry->word_count * sizeof(*words));
        run(entry->operation, words, (const uint8_t *)words + words_size);
        position += sizeof(*entry) + words_size + round_up(entry->data_size);
    }
    gl.recording = recording;
    gl.list_nesting--;
}

void glCallList(GLuint name)
{
    if (RECORD(OP_CALL_LIST, I(name)))
        return;
    call_list(name);
}

void glCallLists(GLsizei count, GLenum type, const GLvoid *lists)
{
    if (count < 0) {
        gl_fail(GL_INVALID_VALUE);
        return;
    }
    const GLubyte *bytes = lists;
    for (int i = 0; i < count; i++) {
        GLuint offset;
        switch (type) {
        case GL_BYTE: offset = (GLuint)((const GLbyte *)lists)[i]; break;
        case GL_UNSIGNED_BYTE: offset = bytes[i]; break;
        case GL_SHORT: offset = (GLuint)((const GLshort *)lists)[i]; break;
        case GL_UNSIGNED_SHORT: offset = ((const GLushort *)lists)[i]; break;
        case GL_INT: offset = (GLuint)((const GLint *)lists)[i]; break;
        case GL_UNSIGNED_INT: offset = ((const GLuint *)lists)[i]; break;
        case GL_FLOAT: offset = (GLuint)(GLint)((const GLfloat *)lists)[i]; break;
        case GL_2_BYTES: offset = (GLuint)bytes[2 * i] << 8 | bytes[2 * i + 1]; break;
        case GL_3_BYTES:
            offset = (GLuint)bytes[3 * i] << 16 | (GLuint)bytes[3 * i + 1] << 8 | bytes[3 * i + 2];
            break;
        case GL_4_BYTES:
            offset = (GLuint)bytes[4 * i] << 24 | (GLuint)bytes[4 * i + 1] << 16 |
                     (GLuint)bytes[4 * i + 2] << 8 | bytes[4 * i + 3];
            break;
        default:
            gl_fail(GL_INVALID_ENUM);
            return;
        }
        /* In a list, what counts is the base when that is called. */
        if (!RECORD(OP_CALL_FROM_BASE, I(offset)))
            call_list(gl.list_base + offset);
    }
}

void glListBase(GLuint base)
{
    if (RECORD(OP_LIST_BASE, I(base)))
        return;
    REQUIRE_OUTSIDE();
    gl.list_base = base;
}

GLuint glGenLists(GLsizei count)
{
    if (gl_is_inside())
        return 0;
    if (count < 0) {
        gl_fail(GL_INVALID_VALUE);
        return 0;
    }
    if (count == 0)
        return 0;
    GLuint first = gl_free_names(&gl.lists, (GLuint)count);
    /* They are empty lists from now on, so nobody else gets them. */
    for (GLuint i = 0; i < (GLuint)count && first; i++) {
        struct list *list = malloc(sizeof(*list));
        if (!list) {
            glDeleteLists(first, (GLsizei)i);
            gl_fail(GL_OUT_OF_MEMORY);
            return 0;
        }
        *list = (struct list){ .object = { .name = first + i } };
        gl_insert(&gl.lists, &list->object);
    }
    return first;
}

void glDeleteLists(GLuint first, GLsizei count)
{
    REQUIRE_OUTSIDE();
    if (count < 0) {
        gl_fail(GL_INVALID_VALUE);
        return;
    }
    for (GLuint i = 0; i < (GLuint)count; i++) {
        struct list *list = (struct list *)gl_find(&gl.lists, first + i);
        if (!list)
            continue;
        gl_take_out(&gl.lists, &list->object);
        free_list(list);
    }
}

GLboolean glIsList(GLuint name)
{
    return !gl_is_inside() && gl_find(&gl.lists, name) != NULL;
}
