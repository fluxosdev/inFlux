#include "internal.h"

/* How a program says where the vertices are: one by one, or as arrays. */

void gl_set_colour(const float colour[4])
{
    if (RECORD(OP_COLOUR, F(colour[0]), F(colour[1]), F(colour[2]), F(colour[3])))
        return;
    memcpy(gl.current.colour, colour, sizeof(gl.current.colour));
    gl_track_colour();
}

void gl_set_normal(const float normal[3])
{
    if (RECORD(OP_NORMAL, F(normal[0]), F(normal[1]), F(normal[2])))
        return;
    memcpy(gl.current.normal, normal, sizeof(gl.current.normal));
}

void gl_set_texture(const float texture[4])
{
    if (RECORD(OP_TEXTURE, F(texture[0]), F(texture[1]), F(texture[2]), F(texture[3])))
        return;
    memcpy(gl.current.texture, texture, sizeof(gl.current.texture));
}

void glEdgeFlag(GLboolean flag)
{
    if (RECORD(OP_EDGE, I(flag)))
        return;
    gl.current.edge = flag;
}

void glEdgeFlagv(const GLboolean *flag)
{
    glEdgeFlag(*flag);
}

/* --- One by one ------------------------------------------------------------ */

/* Make room for more vertices after those that are there. */
static bool make_room(int count)
{
    if (count <= gl.vertex_room - gl.vertex_count)
        return true;
    int room = gl.vertex_room ? gl.vertex_room : 256;
    while (room - gl.vertex_count < count) {
        if (room > INT32_MAX / 2) {
            gl_fail(GL_OUT_OF_MEMORY);
            return false;
        }
        room *= 2;
    }
    struct vertex *vertices = malloc((size_t)room * sizeof(*vertices));
    if (!vertices) {
        gl_fail(GL_OUT_OF_MEMORY);
        return false;
    }
    memcpy(vertices, gl.vertices, (size_t)gl.vertex_count * sizeof(*vertices));
    free(gl.vertices);
    gl.vertices = vertices;
    gl.vertex_room = room;
    return true;
}

void gl_add_vertex(const float position[4])
{
    if (RECORD(OP_VERTEX, F(position[0]), F(position[1]), F(position[2]), F(position[3])))
        return;
    if (gl.mode == NOT_DRAWING || !make_room(1))
        return;
    memcpy(gl.current.position, position, sizeof(gl.current.position));
    gl_process_vertex(&gl.current, &gl.vertices[gl.vertex_count++]);
}

void glBegin(GLenum mode)
{
    if (RECORD(OP_BEGIN, I(mode)))
        return;
    REQUIRE_OUTSIDE();
    if (mode > GL_POLYGON) {
        gl_fail(GL_INVALID_ENUM);
        return;
    }
    gl.mode = mode;
    gl.vertex_count = 0;
}

void glEnd(void)
{
    if (RECORD(OP_END, I(0)))
        return;
    if (gl.mode == NOT_DRAWING) {
        gl_fail(GL_INVALID_OPERATION);
        return;
    }
    GLenum mode = gl.mode;
    gl.mode = NOT_DRAWING;
    gl_assemble(mode, gl.vertices, NULL, gl.vertex_count);
}

void glRectf(GLfloat x1, GLfloat y1, GLfloat x2, GLfloat y2)
{
    glBegin(GL_POLYGON);
    glVertex2f(x1, y1);
    glVertex2f(x2, y1);
    glVertex2f(x2, y2);
    glVertex2f(x1, y2);
    glEnd();
}

void glRects(GLshort x1, GLshort y1, GLshort x2, GLshort y2)
{
    glRectf(x1, y1, x2, y2);
}

void glRecti(GLint x1, GLint y1, GLint x2, GLint y2)
{
    glRectf((float)x1, (float)y1, (float)x2, (float)y2);
}

void glRectd(GLdouble x1, GLdouble y1, GLdouble x2, GLdouble y2)
{
    glRectf((float)x1, (float)y1, (float)x2, (float)y2);
}

/* --- The same for all types of numbers ------------------------------------- */

/* Integers for colours and normals use all of their range for numbers from -1 to 1, or from 0 to 1
 * without a sign. */
#define PLAIN(x)          ((float)(x))
#define FROM_BYTE(x)      ((float)(2 * (x) + 1) / 255.0f)
#define FROM_SHORT(x)     ((float)(2 * (x) + 1) / 65535.0f)
#define FROM_INT(x)       ((float)((2.0 * (x) + 1) / 4294967295.0))
#define FROM_BYTE_UP(x)   ((float)(x) / 255.0f)
#define FROM_SHORT_UP(x)  ((float)(x) / 65535.0f)
#define FROM_INT_UP(x)    ((float)((x) / 4294967295.0))

#define DEFINE_1(name, set, type, suffix, convert) \
    void name##1##suffix(type a) { set((const float[]){ convert(a), 0, 0, 1 }); } \
    void name##1##suffix##v(const type *v) { name##1##suffix(v[0]); }
#define DEFINE_2(name, set, type, suffix, convert) \
    void name##2##suffix(type a, type b) \
    { \
        set((const float[]){ convert(a), convert(b), 0, 1 }); \
    } \
    void name##2##suffix##v(const type *v) { name##2##suffix(v[0], v[1]); }
#define DEFINE_3(name, set, type, suffix, convert) \
    void name##3##suffix(type a, type b, type c) \
    { \
        set((const float[]){ convert(a), convert(b), convert(c), 1 }); \
    } \
    void name##3##suffix##v(const type *v) { name##3##suffix(v[0], v[1], v[2]); }
#define DEFINE_4(name, set, type, suffix, convert) \
    void name##4##suffix(type a, type b, type c, type d) \
    { \
        set((const float[]){ convert(a), convert(b), convert(c), convert(d) }); \
    } \
    void name##4##suffix##v(const type *v) { name##4##suffix(v[0], v[1], v[2], v[3]); }

#define DEFINE_PLAIN(define, name, set) \
    define(name, set, GLshort, s, PLAIN) \
    define(name, set, GLint, i, PLAIN) \
    define(name, set, GLfloat, f, PLAIN) \
    define(name, set, GLdouble, d, PLAIN)

DEFINE_PLAIN(DEFINE_2, glVertex, gl_add_vertex)
DEFINE_PLAIN(DEFINE_3, glVertex, gl_add_vertex)
DEFINE_PLAIN(DEFINE_4, glVertex, gl_add_vertex)
DEFINE_PLAIN(DEFINE_1, glTexCoord, gl_set_texture)
DEFINE_PLAIN(DEFINE_2, glTexCoord, gl_set_texture)
DEFINE_PLAIN(DEFINE_3, glTexCoord, gl_set_texture)
DEFINE_PLAIN(DEFINE_4, glTexCoord, gl_set_texture)

DEFINE_3(glNormal, gl_set_normal, GLbyte, b, FROM_BYTE)
DEFINE_3(glNormal, gl_set_normal, GLshort, s, FROM_SHORT)
DEFINE_3(glNormal, gl_set_normal, GLint, i, FROM_INT)
DEFINE_3(glNormal, gl_set_normal, GLfloat, f, PLAIN)
DEFINE_3(glNormal, gl_set_normal, GLdouble, d, PLAIN)

#define DEFINE_COLOURS(define) \
    define(glColor, gl_set_colour, GLbyte, b, FROM_BYTE) \
    define(glColor, gl_set_colour, GLubyte, ub, FROM_BYTE_UP) \
    define(glColor, gl_set_colour, GLshort, s, FROM_SHORT) \
    define(glColor, gl_set_colour, GLushort, us, FROM_SHORT_UP) \
    define(glColor, gl_set_colour, GLint, i, FROM_INT) \
    define(glColor, gl_set_colour, GLuint, ui, FROM_INT_UP) \
    define(glColor, gl_set_colour, GLfloat, f, PLAIN) \
    define(glColor, gl_set_colour, GLdouble, d, PLAIN)

DEFINE_COLOURS(DEFINE_3)
DEFINE_COLOURS(DEFINE_4)

/* --- Arrays ---------------------------------------------------------------- */

static int type_size(GLenum type)
{
    switch (type) {
    case GL_BYTE:
    case GL_UNSIGNED_BYTE: return 1;
    case GL_SHORT:
    case GL_UNSIGNED_SHORT: return 2;
    case GL_INT:
    case GL_UNSIGNED_INT:
    case GL_FLOAT: return 4;
    case GL_DOUBLE: return 8;
    default: return 0;
    }
}

static void set_array(struct array *array, int min_size, int size, GLenum type, int stride,
                      const void *data)
{
    REQUIRE_OUTSIDE();
    bool is_plain = array == &gl.vertex_array || array == &gl.texture_array;
    if (type_size(type) == 0 || (is_plain && type_size(type) == 1) ||
        (is_plain && (type == GL_UNSIGNED_SHORT || type == GL_UNSIGNED_INT)) ||
        (array == &gl.normal_array && (type == GL_UNSIGNED_BYTE || type == GL_UNSIGNED_SHORT ||
                                       type == GL_UNSIGNED_INT))) {
        gl_fail(GL_INVALID_ENUM);
        return;
    }
    if (size < min_size || size > 4 || stride < 0) {
        gl_fail(GL_INVALID_VALUE);
        return;
    }
    array->size = size;
    array->type = type;
    array->stride = stride ? stride : size * type_size(type);
    array->data = data;
}

void glVertexPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer)
{
    set_array(&gl.vertex_array, 2, size, type, stride, pointer);
}

void glNormalPointer(GLenum type, GLsizei stride, const GLvoid *pointer)
{
    set_array(&gl.normal_array, 3, 3, type, stride, pointer);
}

void glColorPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer)
{
    set_array(&gl.colour_array, 3, size, type, stride, pointer);
}

void glTexCoordPointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer)
{
    set_array(&gl.texture_array, 1, size, type, stride, pointer);
}

/* Get the numbers with an index. What is missing becomes 0, 0, 0 and 1. */
static void fetch(const struct array *array, int index, bool is_plain, float result[4])
{
    const void *data = array->data + (ptrdiff_t)index * array->stride;
    for (int i = 0; i < 4; i++) {
        if (i >= array->size) {
            result[i] = i == 3;
            continue;
        }
        switch (array->type) {
        case GL_BYTE: result[i] = FROM_BYTE(((const GLbyte *)data)[i]); break;
        case GL_UNSIGNED_BYTE: result[i] = FROM_BYTE_UP(((const GLubyte *)data)[i]); break;
        case GL_SHORT: {
            GLshort value = ((const GLshort *)data)[i];
            result[i] = is_plain ? value : FROM_SHORT(value);
            break;
        }
        case GL_UNSIGNED_SHORT: result[i] = FROM_SHORT_UP(((const GLushort *)data)[i]); break;
        case GL_INT: {
            GLint value = ((const GLint *)data)[i];
            result[i] = is_plain ? (float)value : FROM_INT(value);
            break;
        }
        case GL_UNSIGNED_INT: result[i] = FROM_INT_UP(((const GLuint *)data)[i]); break;
        case GL_FLOAT: result[i] = ((const GLfloat *)data)[i]; break;
        case GL_DOUBLE: result[i] = (float)((const GLdouble *)data)[i]; break;
        }
    }
}

void glArrayElement(GLint index)
{
    float values[4];
    if (gl.colour_array.enabled) {
        fetch(&gl.colour_array, index, false, values);
        gl_set_colour(values);
    }
    if (gl.normal_array.enabled) {
        fetch(&gl.normal_array, index, false, values);
        gl_set_normal(values);
    }
    if (gl.texture_array.enabled) {
        fetch(&gl.texture_array, index, true, values);
        gl_set_texture(values);
    }
    if (gl.vertex_array.enabled) {
        fetch(&gl.vertex_array, index, true, values);
        gl_add_vertex(values);
    }
}

static bool can_draw(GLenum mode, int count)
{
    if (gl_is_inside())
        return false;
    if (mode > GL_POLYGON) {
        gl_fail(GL_INVALID_ENUM);
        return false;
    }
    if (count < 0) {
        gl_fail(GL_INVALID_VALUE);
        return false;
    }
    return true;
}

void glDrawArrays(GLenum mode, GLint first, GLsizei count)
{
    if (!can_draw(mode, count) || !gl.vertex_array.enabled)
        return;
    glBegin(mode);
    for (int i = 0; i < count; i++)
        glArrayElement(first + i);
    glEnd();
}

void glDrawElements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
    if (!can_draw(mode, count))
        return;
    if (type != GL_UNSIGNED_BYTE && type != GL_UNSIGNED_SHORT && type != GL_UNSIGNED_INT) {
        gl_fail(GL_INVALID_ENUM);
        return;
    }
    if (count == 0 || !gl.vertex_array.enabled)
        return;
    uint32_t *converted = malloc((size_t)count * sizeof(*converted));
    if (!converted) {
        gl_fail(GL_OUT_OF_MEMORY);
        return;
    }
    uint32_t lowest = UINT32_MAX, highest = 0;
    for (int i = 0; i < count; i++) {
        uint32_t index = type == GL_UNSIGNED_BYTE ? ((const GLubyte *)indices)[i]
                       : type == GL_UNSIGNED_SHORT ? ((const GLushort *)indices)[i]
                       : ((const GLuint *)indices)[i];
        converted[i] = index;
        lowest = index < lowest ? index : lowest;
        highest = index > highest ? index : highest;
    }

    /* Most vertices belong to several triangles, so it is faster to do them all once. */
    if (!gl.recording && highest - lowest < (uint32_t)count) {
        gl.mode = mode;
        gl.vertex_count = 0;
        if (make_room((int)(highest - lowest) + 1)) {
            for (uint32_t index = lowest; index <= highest; index++)
                glArrayElement((GLint)index);
            for (int i = 0; i < count; i++)
                converted[i] -= lowest;
            gl.mode = NOT_DRAWING;
            gl_assemble(mode, gl.vertices, converted, count);
        }
        gl.mode = NOT_DRAWING;
    } else {
        glBegin(mode);
        for (int i = 0; i < count; i++)
            glArrayElement((GLint)converted[i]);
        glEnd();
    }
    free(converted);
}
