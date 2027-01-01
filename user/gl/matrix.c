#include "internal.h"

static const float identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };

static float modelview_matrices[MODELVIEW_DEPTH][16];
static float projection_matrices[OTHER_DEPTH][16];
static float texture_matrices[OTHER_DEPTH][16];

void gl_init_matrices(void)
{
    gl.modelview = (struct matrix_stack){ modelview_matrices, 0, MODELVIEW_DEPTH };
    gl.projection = (struct matrix_stack){ projection_matrices, 0, OTHER_DEPTH };
    gl.texture_matrix = (struct matrix_stack){ texture_matrices, 0, OTHER_DEPTH };
    memcpy(modelview_matrices[0], identity, sizeof(identity));
    memcpy(projection_matrices[0], identity, sizeof(identity));
    memcpy(texture_matrices[0], identity, sizeof(identity));
    gl.matrix_mode = GL_MODELVIEW;
    gl.depth_range[1] = 1;
    gl.has_new_matrices = true;
}

static struct matrix_stack *current_stack(void)
{
    return gl.matrix_mode == GL_MODELVIEW ? &gl.modelview
         : gl.matrix_mode == GL_PROJECTION ? &gl.projection : &gl.texture_matrix;
}

/* result = a * b; it must not be one of them. */
static void multiply(const float a[16], const float b[16], float result[16])
{
    for (int column = 0; column < 4; column++)
        transform(a, b + 4 * column, result + 4 * column);
}

/* --- What follows from the matrices ---------------------------------------- */

/* Normals have to stay at right angles to a surface even if it is stretched in one direction, so
 * they need the inverse of the matrix, with rows and columns exchanged. */
static void find_normal_matrix(const float m[16], float result[9])
{
    /* These are the columns of the inverse, times the determinant. */
    for (int i = 0; i < 3; i++) {
        const float *a = m + 4 * ((i + 1) % 3), *b = m + 4 * ((i + 2) % 3);
        result[3 * i] = a[1] * b[2] - a[2] * b[1];
        result[3 * i + 1] = a[2] * b[0] - a[0] * b[2];
        result[3 * i + 2] = a[0] * b[1] - a[1] * b[0];
    }
    float determinant = dot(m, result);
    /* If there is no inverse, everything is flat, so the direction is all that can be known. */
    float factor = determinant != 0 ? 1 / determinant : 1;
    if (gl.rescale_normal && !gl.normalize) {
        /* If everything is scaled equally, this makes (0, 0, 1) as long again as it was. */
        float length = sqrtf(dot(result + 6, result + 6)) * fabsf(factor);
        if (length > 0)
            factor /= length;
    }
    for (int i = 0; i < 9; i++)
        result[i] *= factor;
}

void gl_update_matrices(void)
{
    if (!gl.has_new_matrices)
        return;
    const float *modelview = gl.modelview.matrices[gl.modelview.top];
    multiply(gl.projection.matrices[gl.projection.top], modelview, gl.combined);
    find_normal_matrix(modelview, gl.normal_matrix);
    const float *texture = gl.texture_matrix.matrices[gl.texture_matrix.top];
    gl.has_texture_matrix = memcmp(texture, identity, sizeof(identity)) != 0;
    gl.has_new_matrices = false;
}

/* --- Functions ------------------------------------------------------------- */

void glMatrixMode(GLenum mode)
{
    if (RECORD(OP_MATRIX_MODE, I(mode)))
        return;
    REQUIRE_OUTSIDE();
    if (mode != GL_MODELVIEW && mode != GL_PROJECTION && mode != GL_TEXTURE) {
        gl_fail(GL_INVALID_ENUM);
        return;
    }
    gl.matrix_mode = mode;
}

void glLoadMatrixf(const GLfloat *m)
{
    if (gl.recording && gl_record(OP_LOAD_MATRIX, (const union word *)m, 16, NULL, 0))
        return;
    REQUIRE_OUTSIDE();
    struct matrix_stack *stack = current_stack();
    memcpy(stack->matrices[stack->top], m, sizeof(identity));
    gl.has_new_matrices = true;
}

void glMultMatrixf(const GLfloat *m)
{
    if (gl.recording && gl_record(OP_MULTIPLY_MATRIX, (const union word *)m, 16, NULL, 0))
        return;
    REQUIRE_OUTSIDE();
    struct matrix_stack *stack = current_stack();
    float result[16];
    multiply(stack->matrices[stack->top], m, result);
    memcpy(stack->matrices[stack->top], result, sizeof(result));
    gl.has_new_matrices = true;
}

void glLoadMatrixd(const GLdouble *m)
{
    float matrix[16];
    for (int i = 0; i < 16; i++)
        matrix[i] = (float)m[i];
    glLoadMatrixf(matrix);
}

void glMultMatrixd(const GLdouble *m)
{
    float matrix[16];
    for (int i = 0; i < 16; i++)
        matrix[i] = (float)m[i];
    glMultMatrixf(matrix);
}

void glLoadIdentity(void)
{
    glLoadMatrixf(identity);
}

void glPushMatrix(void)
{
    if (RECORD(OP_PUSH_MATRIX, I(0)))
        return;
    REQUIRE_OUTSIDE();
    struct matrix_stack *stack = current_stack();
    if (stack->top + 1 == stack->depth) {
        gl_fail(GL_STACK_OVERFLOW);
        return;
    }
    memcpy(stack->matrices[stack->top + 1], stack->matrices[stack->top], sizeof(identity));
    stack->top++;
}

void glPopMatrix(void)
{
    if (RECORD(OP_POP_MATRIX, I(0)))
        return;
    REQUIRE_OUTSIDE();
    struct matrix_stack *stack = current_stack();
    if (stack->top == 0) {
        gl_fail(GL_STACK_UNDERFLOW);
        return;
    }
    stack->top--;
    gl.has_new_matrices = true;
}

void glTranslated(GLdouble x, GLdouble y, GLdouble z)
{
    glMultMatrixd((const double[16]){ 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, y, z, 1 });
}

void glTranslatef(GLfloat x, GLfloat y, GLfloat z)
{
    glTranslated(x, y, z);
}

void glScaled(GLdouble x, GLdouble y, GLdouble z)
{
    glMultMatrixd((const double[16]){ x, 0, 0, 0, 0, y, 0, 0, 0, 0, z, 0, 0, 0, 0, 1 });
}

void glScalef(GLfloat x, GLfloat y, GLfloat z)
{
    glScaled(x, y, z);
}

void glRotated(GLdouble angle, GLdouble x, GLdouble y, GLdouble z)
{
    double length = sqrt(x * x + y * y + z * z);
    if (length == 0) {
        glMultMatrixf(identity);
        return;
    }
    x /= length;
    y /= length;
    z /= length;
    double s = sin(angle * M_PI / 180), c = cos(angle * M_PI / 180), d = 1 - c;
    glMultMatrixd((const double[16]){
        x * x * d + c,     y * x * d + z * s, z * x * d - y * s, 0,
        x * y * d - z * s, y * y * d + c,     z * y * d + x * s, 0,
        x * z * d + y * s, y * z * d - x * s, z * z * d + c,     0,
        0, 0, 0, 1,
    });
}

void glRotatef(GLfloat angle, GLfloat x, GLfloat y, GLfloat z)
{
    glRotated(angle, x, y, z);
}

void glFrustum(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top,
               GLdouble near, GLdouble far)
{
    if (near <= 0 || far <= 0 || near == far || left == right || bottom == top) {
        gl_fail(GL_INVALID_VALUE);
        return;
    }
    double width = right - left, height = top - bottom, depth = far - near;
    glMultMatrixd((const double[16]){
        2 * near / width, 0, 0, 0,
        0, 2 * near / height, 0, 0,
        (right + left) / width, (top + bottom) / height, -(far + near) / depth, -1,
        0, 0, -2 * far * near / depth, 0,
    });
}

void glOrtho(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top,
             GLdouble near, GLdouble far)
{
    if (near == far || left == right || bottom == top) {
        gl_fail(GL_INVALID_VALUE);
        return;
    }
    double width = right - left, height = top - bottom, depth = far - near;
    glMultMatrixd((const double[16]){
        2 / width, 0, 0, 0,
        0, 2 / height, 0, 0,
        0, 0, -2 / depth, 0,
        -(right + left) / width, -(top + bottom) / height, -(far + near) / depth, 1,
    });
}

void glViewport(GLint x, GLint y, GLsizei width, GLsizei height)
{
    if (RECORD(OP_VIEWPORT, I(x), I(y), I(width), I(height)))
        return;
    REQUIRE_OUTSIDE();
    if (width < 0 || height < 0) {
        gl_fail(GL_INVALID_VALUE);
        return;
    }
    gl.viewport[0] = x < -MAX_POSITION ? -MAX_POSITION : x > MAX_POSITION ? MAX_POSITION : x;
    gl.viewport[1] = y < -MAX_POSITION ? -MAX_POSITION : y > MAX_POSITION ? MAX_POSITION : y;
    gl.viewport[2] = width > GPU_MAX_SIZE ? GPU_MAX_SIZE : width;
    gl.viewport[3] = height > GPU_MAX_SIZE ? GPU_MAX_SIZE : height;
    gl.has_new_state = true;
}

static double limit(double value)
{
    return value > 1 ? 1 : value > 0 ? value : 0;
}

void glDepthRange(GLclampd near, GLclampd far)
{
    if (RECORD(OP_DEPTH_RANGE, F(near), F(far)))
        return;
    REQUIRE_OUTSIDE();
    gl.depth_range[0] = limit(near);
    gl.depth_range[1] = limit(far);
    gl.has_new_state = true;
}
