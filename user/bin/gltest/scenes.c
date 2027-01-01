#include "scenes.h"

#include <GL/glu.h>
#include <math.h>
#include <stdint.h>

/* Every scene starts with everything as it is at first, and coordinates from -1 to 1. */

/* Make the coordinates those of the pixels, from the bottom left. */
static void use_pixels(void)
{
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluOrtho2D(0, SCENE_SIZE, 0, SCENE_SIZE);
    glMatrixMode(GL_MODELVIEW);
}

static void use_perspective(void)
{
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(60, 1, 0.5, 50);
    glMatrixMode(GL_MODELVIEW);
}

static void clear(float red, float green, float blue)
{
    glClearColor(red, green, blue, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

/* A rectangle with texture coordinates from 0 to `repeat`. */
static void draw_box(float x, float y, float width, float height, float repeat)
{
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0);
    glVertex2f(x, y);
    glTexCoord2f(repeat, 0);
    glVertex2f(x + width, y);
    glTexCoord2f(repeat, repeat);
    glVertex2f(x + width, y + height);
    glTexCoord2f(0, repeat);
    glVertex2f(x, y + height);
    glEnd();
}

/* A sphere around the origin, whose texture coordinates are longitude and latitude. */
static void draw_sphere(float radius, int slices, int stacks)
{
    for (int i = 0; i < stacks; i++) {
        glBegin(GL_QUAD_STRIP);
        for (int j = 0; j <= slices; j++) {
            float longitude = 2 * (float)M_PI * (float)(j % slices) / (float)slices;
            for (int k = 1; k >= 0; k--) {
                float latitude = (float)M_PI * ((float)(i + k) / (float)stacks - 0.5f);
                float x = cosf(latitude) * sinf(longitude), z = cosf(latitude) * cosf(longitude);
                float y = sinf(latitude);
                glNormal3f(x, y, z);
                glTexCoord2f((float)j / (float)slices, (float)(i + k) / (float)stacks);
                glVertex3f(radius * x, radius * y, radius * z);
            }
        }
        glEnd();
    }
}

/* --- Triangles ------------------------------------------------------------- */

static void draw_triangle(void)
{
    clear(0, 0, 0.25f);
    glBegin(GL_TRIANGLES);
    glColor3f(1, 0, 0);
    glVertex2f(-0.9f, -0.8f);
    glColor3f(0, 1, 0);
    glVertex2f(0.9f, -0.8f);
    glColor3f(0, 0, 1);
    glVertex2f(0, 0.9f);
    glEnd();
}

static void draw_primitives(void)
{
    static const float circle[6][2] = {
        { 1, 0 }, { 0.5f, 0.866f }, { -0.5f, 0.866f }, { -1, 0 }, { -0.5f, -0.866f },
        { 0.5f, -0.866f },
    };
    static const uint8_t zigzag[6] = { 3, 2, 4, 1, 5, 0 };
    clear(1, 1, 1);
    glScalef(1 / 5.0f, 1 / 5.0f, 1);
    for (int mode = GL_POINTS; mode <= GL_POLYGON; mode++) {
        glShadeModel(mode & 1 ? GL_FLAT : GL_SMOOTH);
        glPushMatrix();
        glTranslatef((float)(mode % 4) * 2.4f - 3.6f, 3 - (float)(mode / 4) * 3.0f, 0);
        glPointSize(5);
        glLineWidth(3);
        glBegin((GLenum)mode);
        for (int i = 0; i < 6; i++) {
            int corner = mode == GL_TRIANGLE_STRIP || mode == GL_QUAD_STRIP ? zigzag[i] : i;
            glColor3ub((GLubyte)(corner * 50), (GLubyte)(200 - corner * 30), (GLubyte)(i * 40));
            glVertex2fv(circle[corner]);
        }
        glEnd();
        glPopMatrix();
    }
}

static void draw_lines(void)
{
    clear(0, 0, 0);
    use_pixels();
    glTranslatef(128.3f, 64.2f, 0);
    for (int width = 1; width <= 2; width++) {
        glLineWidth((float)(width * width));
        glBegin(GL_LINES);
        for (int i = 0; i < 24; i++) {
            float angle = (float)i * (float)M_PI / 12 + 0.05f;
            glColor3f(1, (float)i / 24, 0);
            glVertex2f(15 * cosf(angle), 15 * sinf(angle));
            glColor3f(0, 1, (float)i / 24);
            glVertex2f(55 * cosf(angle), 55 * sinf(angle));
        }
        glEnd();
        glTranslatef(0, 127, 0);
    }
    glLoadIdentity();
    for (int i = 1; i <= 9; i++) {
        glPointSize((float)i);
        glColor3f(1, 1, (float)i / 9);
        glBegin(GL_POINTS);
        glVertex2f(10.3f, (float)i * 25.2f);
        glVertex2f(240.7f, (float)i * 24.9f);
        glEnd();
    }
}

static void draw_polygon_modes(void)
{
    clear(0.2f, 0.2f, 0.2f);
    use_perspective();
    glPolygonMode(GL_FRONT, GL_FILL);
    glPolygonMode(GL_BACK, GL_LINE);
    glLineWidth(2);
    for (int i = 0; i < 6; i++) {
        glLoadIdentity();
        glTranslatef((float)(i % 3) * 1.4f - 1.4f, (float)(i / 3) * 1.6f - 0.8f, -4);
        glRotatef((float)i * 60 + 20, 0.3f, 1, 0.1f);
        glColor3f(1, (float)i / 6, 0.3f);
        glRectf(-0.6f, -0.6f, 0.6f, 0.6f);
    }
    glPolygonMode(GL_FRONT_AND_BACK, GL_POINT);
    glPointSize(4);
    glLoadIdentity();
    glColor3f(0, 1, 1);
    glTranslatef(0, 0, -3);
    draw_sphere(0.5f, 8, 6);
}

static void draw_culled(void)
{
    static const GLenum faces[3] = { GL_BACK, GL_FRONT, GL_FRONT_AND_BACK };
    clear(0, 0, 0);
    glEnable(GL_CULL_FACE);
    for (int i = 0; i < 16; i++) {
        float x = (float)(i % 4) * 0.5f - 0.95f, y = (float)(i / 4) * 0.5f - 0.95f;
        glFrontFace(i & 4 ? GL_CW : GL_CCW);
        if (i < 12)
            glCullFace(faces[i % 3]);
        else
            glDisable(GL_CULL_FACE);
        glColor3f(1, (float)(i % 4) / 4, (float)(i / 4) / 4);
        glBegin(GL_TRIANGLES);
        glVertex2f(x, y);
        glVertex2f(x + 0.2f, y);
        glVertex2f(x + 0.1f, y + 0.4f);
        glVertex2f(x + 0.4f, y);
        glVertex2f(x + 0.2f, y);
        glVertex2f(x + 0.3f, y + 0.4f);
        glEnd();
    }
}

/* Triangles that go through all sides of what is visible, some of which are partly behind us. */
static void draw_clipped(void)
{
    clear(0.1f, 0, 0.1f);
    use_perspective();
    glEnable(GL_DEPTH_TEST);
    glBegin(GL_TRIANGLES);
    glColor3f(1, 1, 0);
    glVertex3f(-20, -1, 10);
    glColor3f(0, 1, 1);
    glVertex3f(20, -1, 10);
    glColor3f(1, 0, 1);
    glVertex3f(0, -1, -80);
    glColor3f(1, 0, 0);
    glVertex3f(-30, 3, -8);
    glColor3f(0, 1, 0);
    glVertex3f(30, 3, -8);
    glColor3f(0, 0, 1);
    glVertex3f(3, 60, -20);
    glColor3f(1, 1, 1);
    glVertex3f(0.2f, 0.5f, -0.1f);
    glColor3f(0, 0, 0);
    glVertex3f(1.5f, -0.3f, -3);
    glColor3f(1, 0.5f, 0);
    glVertex3f(0.5f, 1, -3);
    glEnd();
    glViewport(20, 30, 90, 60);
    glLoadIdentity();
    glColor3f(1, 1, 1);
    glRotatef(20, 0, 0, 1);
    glLineWidth(3);
    glBegin(GL_LINES);
    glVertex3f(-5, 0, -2);
    glVertex3f(5, 0.2f, -2);
    glVertex3f(0.1f, -0.2f, 3);
    glVertex3f(-0.1f, 0.3f, -3);
    glEnd();
}

static void draw_scissors(void)
{
    clear(0, 0, 0);
    use_pixels();
    glEnable(GL_SCISSOR_TEST);
    for (int i = 0; i < 6; i++) {
        glScissor(10 + 40 * i, 20 + 13 * i, 37, 100 + 11 * i);
        glClearColor((float)i / 5, 1 - (float)i / 5, 0.5f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glColor3f(1, 1, 1);
        glBegin(GL_TRIANGLES);
        glVertex2f(0, 0);
        glVertex2f(256, 90);
        glVertex2f(100, 256);
        glEnd();
    }
    glDisable(GL_SCISSOR_TEST);
    for (int i = 0; i < 16; i++) {
        glColorMask(i & 1 ? GL_TRUE : GL_FALSE, i & 2 ? GL_TRUE : GL_FALSE,
                    i & 4 ? GL_TRUE : GL_FALSE, i & 8 ? GL_TRUE : GL_FALSE);
        glColor4f(1, 1, 1, 0);
        glRectf((float)i * 16, 0, (float)i * 16 + 14, 30);
        glColor4f(0, 0, 0, 0);
        glRectf((float)i * 16, 10, (float)i * 16 + 7, 25);
    }
}

/* --- Depth ----------------------------------------------------------------- */

static void draw_depth(void)
{
    clear(0.3f, 0.3f, 0.3f);
    glEnable(GL_DEPTH_TEST);
    for (int i = 0; i < 8; i++) {
        float x = (float)(i % 4) * 0.5f - 1, y = (float)(i / 4) - 1;
        glDepthFunc(GL_ALWAYS);
        glColor3f(0, 0, 1);
        glBegin(GL_QUADS);
        glVertex3f(x, y, 0.5f);
        glVertex3f(x + 0.48f, y, 0.5f);
        glVertex3f(x + 0.48f, y + 0.48f, -0.5f);
        glVertex3f(x, y + 0.48f, -0.5f);
        glVertex3f(x, y + 0.5f, 0);
        glVertex3f(x + 0.48f, y + 0.5f, 0);
        glVertex3f(x + 0.48f, y + 0.96f, 0);
        glVertex3f(x, y + 0.96f, 0);
        glEnd();
        glDepthFunc(GL_NEVER + (GLenum)i);
        glDepthMask(i & 1 ? GL_TRUE : GL_FALSE);
        glColor3f(1, 1, 0);
        glBegin(GL_QUADS);
        glVertex3f(x + 0.05f, y + 0.05f, 0);
        glVertex3f(x + 0.43f, y + 0.05f, 0);
        glVertex3f(x + 0.43f, y + 0.92f, 0);
        glVertex3f(x + 0.05f, y + 0.92f, 0);
        glEnd();
        glDepthMask(GL_TRUE);
    }
    /* The second half of what is here is only visible where the depth has not been changed. */
    glDepthFunc(GL_LESS);
    glDepthRange(0.4, 0.5);
    glColor3f(1, 0, 0);
    glRectf(-1, -0.1f, 1, 0.1f);
    glDepthRange(1, 0);
    glColor3f(0, 1, 0);
    glBegin(GL_TRIANGLES);
    glVertex3f(-1, -0.2f, 0.5f);
    glVertex3f(1, -0.2f, -0.5f);
    glVertex3f(0, 0.3f, 0);
    glEnd();
}

static void draw_offset(void)
{
    clear(1, 1, 1);
    use_perspective();
    glEnable(GL_DEPTH_TEST);
    glTranslatef(0, 0, -3);
    glRotatef(40, 1, 0.5f, 0);
    /* The same shapes, moved back and forth: green has to win on the left, and red elsewhere. */
    for (int i = 0; i < 3; i++) {
        float x = (float)i * 0.9f - 1.35f;
        glColor3f(1, 0, 0);
        glDisable(GL_POLYGON_OFFSET_FILL);
        glRectf(x, -1, x + 0.8f, 1);
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(i == 0 ? -1.0f : i == 1 ? 1.0f : 0.0f, i == 0 ? -4.0f : i == 1 ? 4.0f : 100);
        glColor3f(0, 1, 0);
        glRectf(x + 0.1f, -0.9f, x + 0.7f, 0.9f);
    }
}

/* --- Pixels ---------------------------------------------------------------- */

static void draw_blended(void)
{
    static const GLenum factors[11] = {
        GL_ZERO, GL_ONE, GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA,
        GL_ONE_MINUS_DST_ALPHA, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC_COLOR,
        GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA_SATURATE,
    };
    use_pixels();
    glBegin(GL_QUADS);
    glColor4f(1, 0, 0.2f, 0);
    glVertex2f(0, 0);
    glColor4f(0, 1, 0.6f, 1);
    glVertex2f(256, 0);
    glColor4f(1, 0.5f, 0, 0.7f);
    glVertex2f(256, 256);
    glColor4f(0.3f, 0.3f, 1, 0.3f);
    glVertex2f(0, 256);
    glEnd();
    glEnable(GL_BLEND);
    for (int source = 0; source < 11; source++) {
        for (int target = 0; target < 10; target++) {
            float x = (float)target * 25 + 4, y = (float)source * 23 + 2;
            glBlendFunc(factors[source], factors[target]);
            glBegin(GL_QUADS);
            glColor4f(1, 0.2f, 0.4f, 1);
            glVertex2f(x, y);
            glColor4f(0.1f, 0.9f, 0.4f, 0.8f);
            glVertex2f(x + 21, y);
            glColor4f(0.5f, 0.5f, 1, 0.1f);
            glVertex2f(x + 21, y + 19);
            glColor4f(1, 1, 0, 0.5f);
            glVertex2f(x, y + 19);
            glEnd();
        }
    }
    /* Show what has become of alpha as well. */
    glBlendFunc(GL_DST_ALPHA, GL_ZERO);
    glColor4f(1, 1, 1, 1);
    glRectf(240, 0, 256, 256);
}

static void draw_alpha_test(void)
{
    clear(0.5f, 0.5f, 0.5f);
    use_pixels();
    glEnable(GL_ALPHA_TEST);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    for (int i = 0; i < 8; i++) {
        float y = (float)i * 32;
        glAlphaFunc(GL_NEVER + (GLenum)i, 0.4f);
        glBegin(GL_QUADS);
        glColor4f(1, 0, 0, 0);
        glVertex2f(0, y + 2);
        glColor4f(1, 1, 0, 1);
        glVertex2f(200, y + 2);
        glVertex2f(200, y + 30);
        glColor4f(1, 0, 0, 0);
        glVertex2f(0, y + 30);
        /* Here it is exactly the same, or nearly so. */
        glColor4f(0, 1, 0, 0.4f);
        glVertex2f(210, y + 2);
        glVertex2f(225, y + 2);
        glVertex2f(225, y + 30);
        glVertex2f(210, y + 30);
        glColor4f(0, 1, 0, 0.45f);
        glVertex2f(230, y + 2);
        glVertex2f(250, y + 2);
        glVertex2f(250, y + 30);
        glVertex2f(230, y + 30);
        glEnd();
    }
    /* This must only appear where pixels have been left out, along with their depth. */
    glDisable(GL_ALPHA_TEST);
    glColor3f(0, 0, 1);
    glTranslatef(0, 0, -0.5f);
    glRectf(100, 0, 110, 256);
    glRectf(20, 0, 30, 256);
}

/* --- Textures -------------------------------------------------------------- */

/* An image with a different colour for each corner, and lines. */
static void make_image(uint8_t *image, int width, int height)
{
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            uint8_t *pixel = image + 4 * (y * width + x);
            int is_line = (x * 8 / width + y * 8 / height) & 1;
            pixel[0] = (uint8_t)(x * 255 / (width > 1 ? width - 1 : 1));
            pixel[1] = (uint8_t)(y * 255 / (height > 1 ? height - 1 : 1));
            pixel[2] = is_line ? 230 : 40;
            pixel[3] = is_line ? 255 : 90;
        }
    }
}

static void load_image(int components, int width, int height)
{
    static uint8_t image[64 * 64 * 4];
    make_image(image, width, height);
    glTexImage2D(GL_TEXTURE_2D, 0, components, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, image);
}

static void set_filters(GLenum min, GLenum mag)
{
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, (GLint)min);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, (GLint)mag);
}

static void draw_environments(void)
{
    static const GLint formats[6] = { GL_ALPHA, GL_LUMINANCE, GL_LUMINANCE_ALPHA, GL_INTENSITY,
                                      GL_RGB, GL_RGBA };
    static const GLint modes[5] = { GL_MODULATE, GL_REPLACE, GL_DECAL, GL_BLEND, GL_ADD };
    static const GLfloat constant[4] = { 0.2f, 0.8f, 0.9f, 0.6f };
    clear(0.3f, 0.6f, 0.3f);
    use_pixels();
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, constant);
    set_filters(GL_NEAREST, GL_NEAREST);
    for (int i = 0; i < 6; i++) {
        load_image(formats[i], 32, 32);
        for (int j = 0; j < 5; j++) {
            /* It is not defined what this does. */
            if (modes[j] == GL_DECAL && formats[i] != GL_RGB && formats[i] != GL_RGBA)
                continue;
            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, modes[j]);
            glColor4f(1, 0.7f, 0.4f, 0.8f);
            /* This way, no pixel is exactly between two of the texture. */
            draw_box((float)j * 50 + 5.3f, (float)i * 42 + 4.3f, 40, 36, 1);
        }
    }
}

static void draw_filters(void)
{
    static const GLenum filters[6] = {
        GL_NEAREST, GL_LINEAR, GL_NEAREST_MIPMAP_NEAREST, GL_LINEAR_MIPMAP_NEAREST,
        GL_NEAREST_MIPMAP_LINEAR, GL_LINEAR_MIPMAP_LINEAR,
    };
    static uint8_t image[64 * 32 * 4];
    clear(0, 0, 0);
    use_perspective();
    make_image(image, 64, 32);
    gluBuild2DMipmaps(GL_TEXTURE_2D, GL_RGB, 64, 32, GL_RGBA, GL_UNSIGNED_BYTE, image);
    glEnable(GL_TEXTURE_2D);
    for (int i = 0; i < 6; i++) {
        set_filters(filters[i], i & 1 ? GL_LINEAR : GL_NEAREST);
        /* The floor of a long hall. */
        float x = (float)(i % 3) * 0.62f - 0.92f, y = i < 3 ? -0.4f : 0.4f;
        glBegin(GL_QUADS);
        glTexCoord2f(0, 0);
        glVertex3f(x * 2, y, -0.7f);
        glTexCoord2f(1, 0);
        glVertex3f(x * 2 + 1.1f, y, -0.7f);
        glTexCoord2f(1, 8);
        glVertex3f(x * 2 + 1.1f, y, -9);
        glTexCoord2f(0, 8);
        glVertex3f(x * 2, y, -9);
        glEnd();
    }
}

static void draw_wrapped(void)
{
    static const GLint modes[2] = { GL_REPEAT, GL_CLAMP_TO_EDGE };
    clear(0, 0, 0);
    use_pixels();
    glEnable(GL_TEXTURE_2D);
    load_image(GL_RGBA, 8, 16);
    for (int i = 0; i < 8; i++) {
        set_filters(i & 4 ? GL_LINEAR : GL_NEAREST, i & 4 ? GL_LINEAR : GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, modes[i & 1]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, modes[i >> 1 & 1]);
        glPushMatrix();
        glTranslatef((float)(i % 4) * 64 + 2, (float)(i / 4) * 128 + 2, 0);
        glMatrixMode(GL_TEXTURE);
        glPushMatrix();
        glTranslatef(-0.53f, -0.77f, 0);
        glMatrixMode(GL_MODELVIEW);
        draw_box(0, 0, 60, 124, 2.3f);
        glMatrixMode(GL_TEXTURE);
        glPopMatrix();
        glMatrixMode(GL_MODELVIEW);
        glPopMatrix();
    }
}

/* A texture that is projected onto a surface, so the last coordinate matters, and one that turns. */
static void draw_projected(void)
{
    clear(0.1f, 0.1f, 0.1f);
    use_perspective();
    glEnable(GL_TEXTURE_2D);
    load_image(GL_RGB, 64, 64);
    set_filters(GL_LINEAR, GL_LINEAR);
    glTranslatef(0, 0, -2.5f);
    glBegin(GL_QUADS);
    glTexCoord4f(0, 0, 0, 1);
    glVertex2f(-1.3f, -1.3f);
    glTexCoord4f(3, 0, 0, 3);
    glVertex2f(1.3f, -1.3f);
    glTexCoord4f(3, 3, 0, 3);
    glVertex2f(1.3f, 0);
    glTexCoord4f(0, 1, 0, 1);
    glVertex2f(-1.3f, 0);
    glEnd();
    glMatrixMode(GL_TEXTURE);
    glTranslatef(0.5f, 0.5f, 0);
    glRotatef(30, 0, 0, 1);
    glScalef(1.5f, 1.5f, 1);
    glMatrixMode(GL_MODELVIEW);
    glRotatef(-50, 1, 0, 0);
    draw_box(-1.2f, 0.2f, 2.4f, 1.6f, 1);
}

/* Images in several formats, with parts of them left out. */
static void draw_images(void)
{
    static const uint8_t grey[6 * 4] = {
        0, 40, 80, 120, 9, 9, 160, 200, 240, 255, 9, 9,
        255, 200, 150, 100, 9, 9, 50, 0, 50, 100, 9, 9,
    };
    static const GLfloat numbers[4 * 3] = { 1, 0, 0, 0, 1, 0, 0, 0, 1, 1.5f, -1, 0.5f };
    static const GLushort pairs[4 * 2] = { 0, 65535, 65535, 65535, 30000, 20000, 65535, 0 };
    static const uint8_t part[2 * 2 * 3] = { 255, 0, 0, 0, 0, 0, 0, 0, 0, 255, 0, 0 };
    clear(0, 0.4f, 0.4f);
    use_pixels();
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    set_filters(GL_NEAREST, GL_NEAREST);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 6);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, 4, 4, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, grey);
    draw_box(10, 10, 100, 100, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    /* This changes the texture that has just been used, which must not affect what is there. */
    glTexSubImage2D(GL_TEXTURE_2D, 0, 1, 2, 2, 2, GL_BGR, GL_UNSIGNED_BYTE, part);
    draw_box(140, 10, 100, 100, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 2, 2, 0, GL_RGB, GL_FLOAT, numbers);
    draw_box(10, 140, 100, 100, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, 2, 2, 2, 0, GL_LUMINANCE_ALPHA, GL_UNSIGNED_SHORT, pairs);
    draw_box(140, 140, 100, 100, 1);
}

/* More textures and changes than fit into anything at once. */
static void draw_many_textures(void)
{
    clear(0, 0, 0);
    use_pixels();
    glEnable(GL_TEXTURE_2D);
    static GLuint names[1100];
    glGenTextures(1100, names);
    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < 1100; i++) {
            const uint8_t colour[4] = { (uint8_t)(i * 7), (uint8_t)(i * 3 + round * 90),
                                        (uint8_t)(i / 5), 255 };
            glBindTexture(GL_TEXTURE_2D, names[i]);
            if (round == 0) {
                set_filters(GL_NEAREST, GL_NEAREST);
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, colour);
            }
            draw_box((float)(i % 40) * 6 + 2, (float)(i / 40) * 4 + (float)round * 128, 5, 3, 1);
        }
    }
    glDeleteTextures(1100, names);
}

/* --- Light and fog --------------------------------------------------------- */

static void draw_lit(void)
{
    static const GLfloat above[4] = { 1, 2, 2, 0 }, near[4] = { -1.5f, 0.5f, -2.5f, 1 };
    static const GLfloat red[4] = { 0.9f, 0.2f, 0.1f, 1 }, blue[4] = { 0.1f, 0.3f, 1, 1 };
    static const GLfloat white[4] = { 1, 1, 1, 1 }, dark[4] = { 0.1f, 0.1f, 0.1f, 1 };
    clear(0, 0, 0);
    use_perspective();
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_NORMALIZE);
    glLightfv(GL_LIGHT0, GL_POSITION, above);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, dark);
    glLightfv(GL_LIGHT1, GL_POSITION, near);
    glLightfv(GL_LIGHT1, GL_DIFFUSE, blue);
    glLightfv(GL_LIGHT1, GL_SPECULAR, white);
    glLightf(GL_LIGHT1, GL_LINEAR_ATTENUATION, 0.3f);
    for (int i = 0; i < 4; i++) {
        glPushMatrix();
        glTranslatef(i & 1 ? 0.8f : -0.8f, i & 2 ? 0.8f : -0.8f, -3.5f);
        glScalef(1, i == 3 ? 0.5f : 1, 1);
        glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, i & 1 ? white : red);
        glMaterialfv(GL_FRONT, GL_SPECULAR, i & 2 ? white : dark);
        glMaterialf(GL_FRONT, GL_SHININESS, i & 1 ? 12.5f : 40);
        glShadeModel(i == 0 ? GL_FLAT : GL_SMOOTH);
        glLightModeli(GL_LIGHT_MODEL_LOCAL_VIEWER, i == 2);
        if (i == 1)
            glEnable(GL_LIGHT1);
        draw_sphere(0.7f, 24, 16);
        glPopMatrix();
    }
}

static void draw_spots(void)
{
    static const GLfloat position[4] = { 0, 0, 1, 1 }, direction[3] = { 0.1f, 0.1f, -1 };
    clear(0, 0, 0);
    use_perspective();
    glTranslatef(0, 0, -3);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glLightfv(GL_LIGHT0, GL_POSITION, position);
    glLightfv(GL_LIGHT0, GL_SPOT_DIRECTION, direction);
    glLightf(GL_LIGHT0, GL_SPOT_CUTOFF, 35);
    glLightf(GL_LIGHT0, GL_SPOT_EXPONENT, 5);
    glEnable(GL_COLOR_MATERIAL);
    glColorMaterial(GL_FRONT, GL_AMBIENT_AND_DIFFUSE);
    glLightModeli(GL_LIGHT_MODEL_TWO_SIDE, 1);
    static const GLfloat green[4] = { 0, 1, 0, 1 };
    glMaterialfv(GL_BACK, GL_AMBIENT, green);
    for (int row = 0; row < 20; row++) {
        glBegin(GL_QUAD_STRIP);
        for (int column = 0; column <= 20; column++) {
            glColor3f(1, (float)column / 20, (float)row / 20);
            glNormal3f(0, 0, 1);
            float x = (float)column / 10 - 1;
            /* The upper part is seen from the back. */
            float y = (float)row / 10 - 1, step = row < 15 ? 0.1f : -0.1f;
            glVertex3f(x, y + step, 0);
            glVertex3f(x, y, 0);
        }
        glEnd();
    }
}

static void draw_fog(void)
{
    static const GLfloat colour[4] = { 0.6f, 0.7f, 0.8f, 1 };
    static const GLint modes[3] = { GL_LINEAR, GL_EXP, GL_EXP2 };
    glClearColor(0.6f, 0.7f, 0.8f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    use_perspective();
    glEnable(GL_FOG);
    glFogfv(GL_FOG_COLOR, colour);
    glFogf(GL_FOG_START, 1);
    glFogf(GL_FOG_END, 12);
    glFogf(GL_FOG_DENSITY, 0.15f);
    for (int i = 0; i < 3; i++) {
        glFogi(GL_FOG_MODE, modes[i]);
        for (int j = 0; j < 12; j++) {
            glColor3f(j & 1 ? 1 : 0, 0, j & 1 ? 0 : 0.5f);
            float x = (float)i * 0.8f - 1.1f;
            glBegin(GL_QUADS);
            glVertex3f(x, -0.5f, -(float)j - 1);
            glVertex3f(x + 0.6f, -0.5f, -(float)j - 1);
            glVertex3f(x + 0.6f, -0.5f, -(float)j - 2);
            glVertex3f(x, -0.5f, -(float)j - 2);
            glEnd();
        }
    }
}

/* --- Everything together --------------------------------------------------- */

static void draw_world(void)
{
    static const GLfloat sun[4] = { -2, 3, 4, 0 };
    static uint8_t image[64 * 64 * 4];
    clear(0, 0, 0.1f);
    use_perspective();
    gluLookAt(2, 1.5, 3, 0, 0, 0, 0, 1, 0);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glLightfv(GL_LIGHT0, GL_POSITION, sun);
    glEnable(GL_TEXTURE_2D);
    make_image(image, 64, 64);
    gluBuild2DMipmaps(GL_TEXTURE_2D, GL_RGBA, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, image);
    set_filters(GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR);
    GLuint list = glGenLists(1);
    glNewList(list, GL_COMPILE);
    draw_sphere(1, 32, 24);
    glEndList();
    glCallList(list);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
    glDepthMask(GL_FALSE);
    glDisable(GL_LIGHTING);
    glColor4f(0.3f, 0.5f, 1, 0.4f);
    for (int i = 0; i < 4; i++) {
        glPushMatrix();
        glRotatef((float)i * 90, 0, 1, 0);
        glTranslatef(1.4f, 0, 0);
        glScalef(0.4f, 0.4f, 0.4f);
        glCallList(list);
        glPopMatrix();
    }
    glDeleteLists(list, 1);
}

/* Vertices from arrays, so many that it takes several calls to draw them, and small triangles. */
static void draw_arrays(void)
{
    enum { SIZE = 180 };
    static GLfloat places[(SIZE + 1) * (SIZE + 1)][3];
    static GLubyte colours[(SIZE + 1) * (SIZE + 1)][4];
    static GLuint indices[SIZE * SIZE * 6];
    int count = 0;
    for (int y = 0; y <= SIZE; y++) {
        for (int x = 0; x <= SIZE; x++) {
            int i = y * (SIZE + 1) + x;
            float u = (float)x / SIZE * 2 - 1, v = (float)y / SIZE * 2 - 1;
            places[i][0] = u * 1.6f;
            places[i][1] = 0.25f * cosf(9 * sqrtf(u * u + v * v));
            places[i][2] = v * 1.6f;
            colours[i][0] = (GLubyte)(x * 240 / SIZE);
            colours[i][1] = (GLubyte)(y * 240 / SIZE);
            colours[i][2] = (GLubyte)(127 + 400 * places[i][1]);
            colours[i][3] = 255;
            if (x < SIZE && y < SIZE) {
                const int corners[6] = { i, i + SIZE + 1, i + 1, i + 1, i + SIZE + 1, i + SIZE + 2 };
                for (int j = 0; j < 6; j++)
                    indices[count++] = (GLuint)corners[j];
            }
        }
    }
    clear(0, 0, 0);
    use_perspective();
    gluLookAt(0, 2, 3, 0, 0, 0, 0, 1, 0);
    glEnable(GL_DEPTH_TEST);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(3, GL_FLOAT, 0, places);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, colours);
    glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_INT, indices);
    glLoadIdentity();
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glDisable(GL_DEPTH_TEST);
    glScalef(0.2f, 0.2f, 1);
    glTranslatef(-2.5f, 3, 0);
    glDrawArrays(GL_TRIANGLE_STRIP, SIZE + 1, 2 * SIZE);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
}

/* --- The list -------------------------------------------------------------- */

const struct scene scenes[] = {
    { "triangle", draw_triangle, 3, 4,
      { { 152, 203, 0x000040 }, { 112, 28, 0x8F6D03 },
        { 152, 191, 0x0339C2 }, { 212, 63, 0x0CC72C } } },
    { "primitives", draw_primitives, 8, 4,
      { { 86, 86, 0xFFFFFF }, { 98, 38, 0x00C800 },
        { 153, 182, 0xD747AC }, { 91, 143, 0x32AA78 } } },
    { "lines and points", draw_lines, 10, 4,
      { { 52, 36, 0x000000 }, { 8, 151, 0xFFFFAA },
        { 12, 226, 0xFFFFFF }, { 10, 75, 0xFFFF55 } } },
    { "polygon modes", draw_polygon_modes, 10, 4,
      { { 194, 131, 0x333333 }, { 119, 60, 0xFF2A4C },
        { 187, 197, 0xFFD44C }, { 96, 145, 0x00FFFF } } },
    { "culling", draw_culled, 3, 4,
      { { 249, 212, 0x000000 }, { 24, 73, 0xFF0040 },
        { 206, 223, 0xFFBFBF }, { 170, 74, 0xFF8040 } } },
    { "clipping", draw_clipped, 10, 4,
      { { 32, 43, 0x99DB8A }, { 127, 133, 0x1A001A },
        { 157, 228, 0x798203 }, { 249, 168, 0xA39F9B } } },
    { "scissors and masks", draw_scissors, 3, 4,
      { { 42, 100, 0xFFFFFF }, { 24, 235, 0x000000 },
        { 241, 210, 0xFF0080 }, { 15, 78, 0x00FF80 } } },
    { "depth", draw_depth, 5, 4,
      { { 73, 93, 0x0000FF }, { 219, 222, 0xFFFF00 },
        { 119, 123, 0xFF0000 }, { 18, 106, 0x00FF00 } } },
    { "polygon offset", draw_offset, 5, 4,
      { { 214, 94, 0xFFFFFF }, { 8, 169, 0xFF0000 },
        { 64, 82, 0x00FF00 }, { 219, 67, 0xFFFFFF } } },
    { "blending", draw_blended, 5, 4,
      { { 7, 160, 0x9431AB }, { 204, 160, 0xD37C25 },
        { 19, 109, 0x191320 }, { 244, 69, 0xDFDFDF } } },
    { "alpha test", draw_alpha_test, 8, 4,
      { { 173, 242, 0xFFDD00 }, { 227, 22, 0x808080 },
        { 26, 82, 0x0000FF }, { 233, 142, 0x00FF00 } } },
    { "texture environments", draw_environments, 3, 4,
      { { 182, 127, 0x4C994C }, { 172, 15, 0xDBAD61 },
        { 237, 49, 0xDBEBDB }, { 78, 15, 0x8BA255 } } },
    { "texture filters", draw_filters, 30, 4,
      { { 155, 108, 0x000000 }, { 84, 17, 0x6615E6 },
        { 123, 38, 0x864528 }, { 242, 9, 0xE608E6 } } },
    { "texture wrapping", draw_wrapped, 10, 4,
      { { 67, 14, 0x0077E6 }, { 158, 32, 0x910028 },
        { 181, 108, 0x6DFF28 }, { 198, 146, 0x000028 } } },
    { "texture coordinates", draw_projected, 10, 4,
      { { 241, 156, 0x1A1A1A }, { 209, 34, 0xF23428 },
        { 42, 68, 0x4D9628 }, { 161, 30, 0xD832E6 } } },
    { "texture images", draw_images, 3, 4,
      { { 62, 232, 0xFF0080 }, { 33, 176, 0xFF0000 },
        { 128, 78, 0x006666 }, { 25, 211, 0x0000FF } } },
    { "many textures", draw_many_textures, 3, 4,
      { { 139, 237, 0x000000 }, { 221, 221, 0x2434BF },
        { 88, 141, 0xAA921A }, { 10, 5, 0x1F7B08 } } },
    { "light", draw_lit, 5, 4,
      { { 13, 67, 0x000000 }, { 102, 95, 0xD52F18 },
        { 193, 197, 0xFFFFFF }, { 67, 46, 0x771A0D } } },
    { "spotlight", draw_spots, 5, 4,
      { { 215, 208, 0x000000 }, { 151, 140, 0xFDAD91 },
        { 185, 156, 0x817354 }, { 189, 95, 0x332F0D } } },
    { "fog", draw_fog, 5, 4,
      { { 16, 208, 0x99B2CC }, { 228, 47, 0x060783 },
        { 55, 85, 0xF01A1E }, { 137, 102, 0xCE5662 } } },
    { "lists", draw_world, 10, 4,
      { { 219, 88, 0x031776 }, { 91, 156, 0xC99820 },
        { 100, 170, 0xBD9FB0 }, { 109, 161, 0x048F1D } } },
    { "arrays", draw_arrays, 10, 4,
      { { 39, 18, 0x000000 }, { 166, 35, 0x98EA28 },
        { 124, 76, 0x75D7BF }, { 34, 61, 0x20CE1C } } },
};

const int scene_count = sizeof(scenes) / sizeof(scenes[0]);
