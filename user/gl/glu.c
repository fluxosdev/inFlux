#include <GL/glu.h>

#include "internal.h"

void gluPerspective(GLdouble angle, GLdouble aspect, GLdouble near, GLdouble far)
{
    double top = near * tan(angle * M_PI / 360);
    glFrustum(-top * aspect, top * aspect, -top, top, near, far);
}

void gluOrtho2D(GLdouble left, GLdouble right, GLdouble bottom, GLdouble top)
{
    glOrtho(left, right, bottom, top, -1, 1);
}

static void normalize(double v[3])
{
    double length = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    for (int i = 0; i < 3 && length > 0; i++)
        v[i] /= length;
}

static void cross(const double a[3], const double b[3], double result[3])
{
    for (int i = 0; i < 3; i++)
        result[i] = a[(i + 1) % 3] * b[(i + 2) % 3] - a[(i + 2) % 3] * b[(i + 1) % 3];
}

void gluLookAt(GLdouble eye_x, GLdouble eye_y, GLdouble eye_z,
               GLdouble centre_x, GLdouble centre_y, GLdouble centre_z,
               GLdouble up_x, GLdouble up_y, GLdouble up_z)
{
    double ahead[3] = { centre_x - eye_x, centre_y - eye_y, centre_z - eye_z };
    double up[3] = { up_x, up_y, up_z }, side[3];
    normalize(ahead);
    cross(ahead, up, side);
    normalize(side);
    cross(side, ahead, up);
    glMultMatrixd((const double[16]){
        side[0], up[0], -ahead[0], 0,
        side[1], up[1], -ahead[1], 0,
        side[2], up[2], -ahead[2], 0,
        0, 0, 0, 1,
    });
    glTranslated(-eye_x, -eye_y, -eye_z);
}

/* --- Images ---------------------------------------------------------------- */

/* Change the size of an image. Every new pixel is the average of the area of the old image that it
 * covers, or if it is larger now, what is between the centres of old pixels. */
static uint32_t *resize(const uint32_t *old, int old_width, int old_height, int width, int height)
{
    uint32_t *result = malloc((size_t)width * (size_t)height * sizeof(*result));
    if (!result)
        return NULL;
    double step_x = (double)old_width / width, step_y = (double)old_height / height;
    double reach_x = step_x > 1 ? step_x : 1, reach_y = step_y > 1 ? step_y : 1;
    for (int y = 0; y < height; y++) {
        double top = (y + 0.5) * step_y - reach_y / 2, bottom = top + reach_y;
        for (int x = 0; x < width; x++) {
            double left = (x + 0.5) * step_x - reach_x / 2, right = left + reach_x;
            double sums[4] = { 0 }, total = 0;
            for (int row = (int)floor(top); row < bottom; row++) {
                double from = row > top ? row : top, to = row + 1 < bottom ? row + 1 : bottom;
                int source_row = row < 0 ? 0 : row >= old_height ? old_height - 1 : row;
                double share_y = to - from;
                for (int column = (int)floor(left); column < right; column++) {
                    from = column > left ? column : left;
                    to = column + 1 < right ? column + 1 : right;
                    int source = column < 0 ? 0 : column >= old_width ? old_width - 1 : column;
                    uint32_t colour = old[(size_t)source_row * (size_t)old_width + (size_t)source];
                    double share = share_y * (to - from);
                    for (int i = 0; i < 4; i++)
                        sums[i] += share * (colour >> 8 * i & 0xFF);
                    total += share;
                }
            }
            uint32_t colour = 0;
            for (int i = 0; i < 4; i++)
                colour |= (uint32_t)(sums[i] / total + 0.5) << 8 * i;
            result[(size_t)y * (size_t)width + (size_t)x] = colour;
        }
    }
    return result;
}

static int next_size(int size)
{
    int result = 1;
    while (result < size && result < GPU_MAX_TEXTURE_SIZE)
        result *= 2;
    return result;
}

GLint gluBuild2DMipmaps(GLenum target, GLint components, GLsizei width, GLsizei height,
                        GLenum format, GLenum type, const void *pixels)
{
    if (width < 1 || height < 1)
        return GL_INVALID_VALUE;
    uint32_t *image = malloc((size_t)width * (size_t)height * sizeof(*image));
    if (!image)
        return GL_OUT_OF_MEMORY;
    if (!gl_unpack_pixels(format, type, width, height, pixels, image)) {
        free(image);
        return GL_INVALID_ENUM;
    }
    int old_width = width, old_height = height;
    width = next_size(width);
    height = next_size(height);
    struct pixel_storage unpack = gl.unpack;
    gl.unpack = (struct pixel_storage){ .alignment = 4 };
    for (int level = 0;; level++) {
        if (width != old_width || height != old_height) {
            uint32_t *next = resize(image, old_width, old_height, width, height);
            free(image);
            image = next;
        }
        if (!image)
            break;
        glTexImage2D(target, level, components, width, height, 0, GL_BGRA, GL_UNSIGNED_BYTE, image);
        old_width = width;
        old_height = height;
        if (width == 1 && height == 1)
            break;
        width = width > 1 ? width / 2 : 1;
        height = height > 1 ? height / 2 : 1;
    }
    gl.unpack = unpack;
    free(image);
    return image ? 0 : GL_OUT_OF_MEMORY;
}

const GLubyte *gluErrorString(GLenum error)
{
    const char *text = NULL;
    switch (error) {
    case GL_NO_ERROR: text = "no error"; break;
    case GL_INVALID_ENUM: text = "invalid enumerant"; break;
    case GL_INVALID_VALUE: text = "invalid value"; break;
    case GL_INVALID_OPERATION: text = "invalid operation"; break;
    case GL_STACK_OVERFLOW: text = "stack overflow"; break;
    case GL_STACK_UNDERFLOW: text = "stack underflow"; break;
    case GL_OUT_OF_MEMORY: text = "out of memory"; break;
    }
    return (const GLubyte *)text;
}
