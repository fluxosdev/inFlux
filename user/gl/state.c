#include "internal.h"

/* Functions that only change how things are drawn from then on. */

static bool is_comparison(GLenum function)
{
    if (function >= GL_NEVER && function <= GL_ALWAYS)
        return true;
    gl_fail(GL_INVALID_ENUM);
    return false;
}

static float limit(double value)
{
    return value > 1 ? 1 : value > 0 ? (float)value : 0;
}

void glClearColor(GLclampf red, GLclampf green, GLclampf blue, GLclampf alpha)
{
    if (RECORD(OP_CLEAR_COLOUR, F(red), F(green), F(blue), F(alpha)))
        return;
    REQUIRE_OUTSIDE();
    gl.clear_colour[0] = limit(red);
    gl.clear_colour[1] = limit(green);
    gl.clear_colour[2] = limit(blue);
    gl.clear_colour[3] = limit(alpha);
}

void glClearDepth(GLclampd depth)
{
    if (RECORD(OP_CLEAR_DEPTH, F(depth)))
        return;
    REQUIRE_OUTSIDE();
    gl.clear_depth = limit(depth);
}

void glColorMask(GLboolean red, GLboolean green, GLboolean blue, GLboolean alpha)
{
    if (RECORD(OP_COLOUR_MASK, I(red), I(green), I(blue), I(alpha)))
        return;
    REQUIRE_OUTSIDE();
    gl.colour_mask[0] = red;
    gl.colour_mask[1] = green;
    gl.colour_mask[2] = blue;
    gl.colour_mask[3] = alpha;
    gl.has_new_state = true;
}

void glDepthMask(GLboolean enabled)
{
    if (RECORD(OP_DEPTH_MASK, I(enabled)))
        return;
    REQUIRE_OUTSIDE();
    gl.depth_mask = enabled;
    gl.has_new_state = true;
}

void glDepthFunc(GLenum function)
{
    if (RECORD(OP_DEPTH_FUNCTION, I(function)))
        return;
    REQUIRE_OUTSIDE();
    if (!is_comparison(function))
        return;
    gl.depth_function = function;
    gl.has_new_state = true;
}

void glAlphaFunc(GLenum function, GLclampf reference)
{
    if (RECORD(OP_ALPHA_FUNCTION, I(function), F(reference)))
        return;
    REQUIRE_OUTSIDE();
    if (!is_comparison(function))
        return;
    gl.alpha_function = function;
    gl.alpha_reference = limit(reference);
    gl.has_new_state = true;
}

void glBlendFunc(GLenum source, GLenum target)
{
    if (RECORD(OP_BLEND_FUNCTION, I(source), I(target)))
        return;
    REQUIRE_OUTSIDE();
    /* The factors that both can have are those of later versions. */
    bool is_source_known = source <= GL_ONE ||
                           (source >= GL_SRC_COLOR && source <= GL_SRC_ALPHA_SATURATE);
    bool is_target_known = target <= GL_ONE ||
                           (target >= GL_SRC_COLOR && target <= GL_ONE_MINUS_DST_COLOR);
    if (!is_source_known || !is_target_known) {
        gl_fail(GL_INVALID_ENUM);
        return;
    }
    gl.blend_source = source;
    gl.blend_target = target;
    gl.has_new_state = true;
}

void glScissor(GLint x, GLint y, GLsizei width, GLsizei height)
{
    if (RECORD(OP_SCISSOR, I(x), I(y), I(width), I(height)))
        return;
    REQUIRE_OUTSIDE();
    if (width < 0 || height < 0) {
        gl_fail(GL_INVALID_VALUE);
        return;
    }
    gl.scissor[0] = x;
    gl.scissor[1] = y;
    gl.scissor[2] = width;
    gl.scissor[3] = height;
    gl.has_new_state = true;
}

/* There is only one image to draw into, whatever it is called. */
void glDrawBuffer(GLenum buffer)
{
    if (RECORD(OP_DRAW_BUFFER, I(buffer)))
        return;
    REQUIRE_OUTSIDE();
    if (buffer != GL_NONE && buffer != GL_FRONT && buffer != GL_BACK &&
        buffer != GL_FRONT_AND_BACK) {
        gl_fail(GL_INVALID_ENUM);
        return;
    }
    gl.draw_buffer = buffer;
    gl.has_new_state = true;
}

void glReadBuffer(GLenum buffer)
{
    if (RECORD(OP_READ_BUFFER, I(buffer)))
        return;
    REQUIRE_OUTSIDE();
    if (buffer != GL_FRONT && buffer != GL_BACK)
        gl_fail(GL_INVALID_ENUM);
    else
        gl.read_buffer = buffer;
}

void glPointSize(GLfloat size)
{
    if (RECORD(OP_POINT_SIZE, F(size)))
        return;
    REQUIRE_OUTSIDE();
    if (size > 0)
        gl.point_size = size;
    else
        gl_fail(GL_INVALID_VALUE);
}

void glLineWidth(GLfloat width)
{
    if (RECORD(OP_LINE_WIDTH, F(width)))
        return;
    REQUIRE_OUTSIDE();
    if (width > 0)
        gl.line_width = width;
    else
        gl_fail(GL_INVALID_VALUE);
}

static bool is_face(GLenum face)
{
    if (face == GL_FRONT || face == GL_BACK || face == GL_FRONT_AND_BACK)
        return true;
    gl_fail(GL_INVALID_ENUM);
    return false;
}

void glPolygonMode(GLenum face, GLenum mode)
{
    if (RECORD(OP_POLYGON_MODE, I(face), I(mode)))
        return;
    REQUIRE_OUTSIDE();
    if (!is_face(face))
        return;
    if (mode != GL_POINT && mode != GL_LINE && mode != GL_FILL) {
        gl_fail(GL_INVALID_ENUM);
        return;
    }
    if (face != GL_BACK)
        gl.polygon_modes[0] = mode;
    if (face != GL_FRONT)
        gl.polygon_modes[1] = mode;
}

void glPolygonOffset(GLfloat factor, GLfloat units)
{
    if (RECORD(OP_POLYGON_OFFSET, F(factor), F(units)))
        return;
    REQUIRE_OUTSIDE();
    gl.offset_factor = factor;
    gl.offset_units = units;
    gl.has_new_state = true;
}

void glCullFace(GLenum face)
{
    if (RECORD(OP_CULL_FACE, I(face)))
        return;
    REQUIRE_OUTSIDE();
    if (is_face(face))
        gl.culled_face = face;
}

void glFrontFace(GLenum direction)
{
    if (RECORD(OP_FRONT_FACE, I(direction)))
        return;
    REQUIRE_OUTSIDE();
    if (direction != GL_CW && direction != GL_CCW)
        gl_fail(GL_INVALID_ENUM);
    else
        gl.front_face = direction;
}

/* Everything is drawn as well as possible anyway. */
void glHint(GLenum target, GLenum mode)
{
    if (RECORD(OP_HINT, I(target), I(mode)))
        return;
    REQUIRE_OUTSIDE();
    if (target < GL_PERSPECTIVE_CORRECTION_HINT || target > GL_FOG_HINT || mode < GL_DONT_CARE ||
        mode > GL_NICEST)
        gl_fail(GL_INVALID_ENUM);
}

/* --- Fog ------------------------------------------------------------------- */

void glFogfv(GLenum name, const GLfloat *source)
{
    float values[4] = { 0 };
    memcpy(values, source, (name == GL_FOG_COLOR ? 4 : 1) * sizeof(float));
    if (RECORD(OP_FOG, I(name), F(values[0]), F(values[1]), F(values[2]), F(values[3])))
        return;
    REQUIRE_OUTSIDE();
    GLenum mode = (GLenum)values[0];
    switch (name) {
    case GL_FOG_MODE:
        if (mode != GL_LINEAR && mode != GL_EXP && mode != GL_EXP2)
            gl_fail(GL_INVALID_ENUM);
        else
            gl.fog_mode = mode;
        break;
    case GL_FOG_DENSITY:
        if (values[0] < 0)
            gl_fail(GL_INVALID_VALUE);
        else
            gl.fog_density = values[0];
        break;
    case GL_FOG_START: gl.fog_start = values[0]; break;
    case GL_FOG_END: gl.fog_end = values[0]; break;
    case GL_FOG_INDEX: gl.fog_index = values[0]; break;
    case GL_FOG_COLOR:
        for (int i = 0; i < 4; i++)
            gl.fog_colour[i] = limit(values[i]);
        gl.has_new_state = true;
        break;
    default: gl_fail(GL_INVALID_ENUM);
    }
}

void glFogiv(GLenum name, const GLint *values)
{
    float converted[4] = { 0 };
    if (name == GL_FOG_COLOR)
        for (int i = 0; i < 4; i++)
            converted[i] = (float)((2.0 * values[i] + 1) / 4294967295.0);
    else
        converted[0] = (float)values[0];
    glFogfv(name, converted);
}

void glFogf(GLenum name, GLfloat value)
{
    if (name == GL_FOG_COLOR)
        gl_fail(GL_INVALID_ENUM);
    else
        glFogfv(name, &value);
}

void glFogi(GLenum name, GLint value)
{
    glFogf(name, (float)value);
}
