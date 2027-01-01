#include "internal.h"

/* Making triangles of what glBegin can draw. The image needs nothing else, as points and lines are
 * triangles as well. */

/* What `edges` of a triangle consists of: the lines that start at each of its vertices. */
#define EDGE_A 1
#define EDGE_B 2
#define EDGE_C 4

static void emit(struct gpu_vertex *result, const struct vertex *vertex, const float colour[4])
{
    memcpy(result->position, vertex->position, sizeof(result->position));
    memcpy(result->colour, colour, sizeof(result->colour));
    memcpy(result->texture, vertex->texture, sizeof(result->texture));
    result->fog = vertex->fog;
}

/* --- Points and lines ------------------------------------------------------ */

static float limit_width(float width)
{
    width = floorf(width + 0.5f);
    return width < 1 ? 1 : width > MAX_WIDTH ? MAX_WIDTH : width;
}

/* How far a position is inside of one of the six planes around what is visible. */
static float distance(const float position[4], int plane)
{
    float value = position[plane / 2];
    return position[3] + (plane & 1 ? value : -value);
}

/* A square of six vertices, with corners at two places. The offset is how far they are from those,
 * where 1 is half of the viewport. */
static void draw_box(enum primitive primitive, const struct vertex *a, const struct vertex *b,
                     const float *colour_a, const float *colour_b, float x, float y, bool is_point)
{
    struct gpu_vertex *result = gl_take_vertices(primitive, 6);
    if (!result)
        return;
    static const uint8_t ends[6] = { 0, 0, 1, 1, 0, 1 };
    static const int8_t signs[6] = { -1, 1, -1, -1, 1, 1 };
    for (int i = 0; i < 6; i++) {
        const struct vertex *vertex = ends[i] ? b : a;
        emit(&result[i], vertex, ends[i] ? colour_b : colour_a);
        float w = vertex->position[3];
        /* For a point, the ends are its left and its right side. */
        result[i].position[0] += w * x * (is_point ? (ends[i] ? 1 : -1) : signs[i]);
        result[i].position[1] += w * y * signs[i];
    }
}

static void draw_point(enum primitive primitive, const struct vertex *vertex, const float *colour)
{
    for (int plane = 0; plane < 6; plane++)
        if (!(distance(vertex->position, plane) >= 0))
            return;
    if (gl.viewport[2] == 0 || gl.viewport[3] == 0)
        return;
    float size = limit_width(gl.point_size);
    draw_box(primitive, vertex, vertex, colour, colour, size / (float)gl.viewport[2],
             size / (float)gl.viewport[3], true);
}

static void mix(float *result, const float *a, const float *b, float share, int count)
{
    for (int i = 0; i < count; i++)
        result[i] = a[i] + (b[i] - a[i]) * share;
}

/* The part of a line that goes from one share of it to another. */
static struct vertex line_end(const struct vertex *a, const struct vertex *b, const float *colour_a,
                              const float *colour_b, float share)
{
    struct vertex result;
    mix(result.position, a->position, b->position, share, 4);
    mix(result.colours[0], colour_a, colour_b, share, 4);
    mix(result.texture, a->texture, b->texture, share, 3);
    result.fog = a->fog + (b->fog - a->fog) * share;
    return result;
}

static void draw_line(enum primitive primitive, const struct vertex *a, const struct vertex *b,
                      const float *colour_a, const float *colour_b)
{
    /* Take only what is visible, as the width does not make sense for anything behind us. */
    float start = 0, end = 1;
    for (int plane = 0; plane < 6; plane++) {
        float from = distance(a->position, plane), to = distance(b->position, plane);
        if (!(from >= 0 || to >= 0))
            return;
        if (from < 0)
            start = fmaxf(start, from / (from - to));
        else if (to < 0)
            end = fminf(end, from / (from - to));
    }
    if (!(start < end) || gl.viewport[2] == 0 || gl.viewport[3] == 0)
        return;
    struct vertex first = line_end(a, b, colour_a, colour_b, start);
    struct vertex last = line_end(a, b, colour_a, colour_b, end);
    if (!(first.position[3] > 0 && last.position[3] > 0))
        return;

    /* A line that is more horizontal than vertical has its width from top to bottom. */
    float width = (float)gl.viewport[2], height = (float)gl.viewport[3];
    float dx = width * (last.position[0] / last.position[3] - first.position[0] / first.position[3]);
    float dy = height * (last.position[1] / last.position[3] -
                         first.position[1] / first.position[3]);
    float size = limit_width(gl.line_width);
    bool is_horizontal = fabsf(dx) >= fabsf(dy);
    draw_box(primitive, &first, &last, first.colours[0], last.colours[0],
             is_horizontal ? 0 : size / width, is_horizontal ? size / height : 0, false);
}

/* --- Triangles ------------------------------------------------------------- */

/* Which way round three vertices are: more than 0 is counterclockwise. This also works if some of
 * them are behind us. */
static double orientation(const float a[4], const float b[4], const float c[4])
{
    return a[0] * ((double)b[1] * c[3] - (double)c[1] * b[3]) -
           a[1] * ((double)b[0] * c[3] - (double)c[0] * b[3]) +
           a[3] * ((double)b[0] * c[1] - (double)c[0] * b[1]);
}

static void draw_triangle(const struct vertex *a, const struct vertex *b, const struct vertex *c,
                          const struct vertex *provoking, int edges)
{
    double turn = orientation(a->position, b->position, c->position);
    bool is_back = gl.front_face == GL_CCW ? turn < 0 : turn > 0;
    if (gl.cull_face && (gl.culled_face == GL_FRONT_AND_BACK ||
                         (gl.culled_face == GL_BACK) == is_back))
        return;

    const float *colours[3] = { a->colours[is_back], b->colours[is_back], c->colours[is_back] };
    if (gl.shade_model == GL_FLAT)
        colours[0] = colours[1] = colours[2] = provoking->colours[is_back];

    const struct vertex *vertices[3] = { a, b, c };
    GLenum mode = gl.polygon_modes[is_back];
    if (mode == GL_FILL) {
        struct gpu_vertex *result = turn != 0 ? gl_take_vertices(PRIMITIVE_FILL, 3) : NULL;
        for (int i = 0; i < 3 && result; i++)
            emit(&result[i], vertices[i], colours[i]);
        return;
    }
    for (int i = 0; i < 3; i++) {
        int next = (i + 1) % 3;
        if (!(edges & 1 << i))
            continue;
        if (mode == GL_LINE)
            draw_line(PRIMITIVE_LINE, vertices[i], vertices[next], colours[i], colours[next]);
        else
            draw_point(PRIMITIVE_POINT, vertices[i], colours[i]);
    }
}

/* The edges of a triangle whose vertices say so themselves. */
static int own_edges(const struct vertex *a, const struct vertex *b, const struct vertex *c)
{
    return (a->edge ? EDGE_A : 0) | (b->edge ? EDGE_B : 0) | (c->edge ? EDGE_C : 0);
}

/* --- Everything ------------------------------------------------------------ */

void gl_assemble(GLenum mode, const struct vertex *vertices, const uint32_t *indices, int count)
{
#define V(i) (&vertices[indices ? indices[i] : (uint32_t)(i)])
    switch (mode) {
    case GL_POINTS:
        for (int i = 0; i < count; i++)
            draw_point(PRIMITIVE_PLAIN, V(i), V(i)->colours[0]);
        break;
    case GL_LINES:
    case GL_LINE_STRIP:
    case GL_LINE_LOOP:
        for (int i = 0; i + 1 < count + (mode == GL_LINE_LOOP); i += mode == GL_LINES ? 2 : 1) {
            const struct vertex *a = V(i), *b = V((i + 1) % count);
            const float *colour = b->colours[0];
            draw_line(PRIMITIVE_PLAIN, a, b, gl.shade_model == GL_FLAT ? colour : a->colours[0],
                      colour);
        }
        break;
    case GL_TRIANGLES:
        for (int i = 0; i + 2 < count; i += 3)
            draw_triangle(V(i), V(i + 1), V(i + 2), V(i + 2),
                          own_edges(V(i), V(i + 1), V(i + 2)));
        break;
    case GL_TRIANGLE_STRIP:
        for (int i = 0; i + 2 < count; i++) {
            /* Every other one is the wrong way round. */
            int odd = i & 1;
            draw_triangle(V(i + odd), V(i + 1 - odd), V(i + 2), V(i + 2),
                          EDGE_A | EDGE_B | EDGE_C);
        }
        break;
    case GL_TRIANGLE_FAN:
        for (int i = 1; i + 1 < count; i++)
            draw_triangle(V(0), V(i), V(i + 1), V(i + 1), EDGE_A | EDGE_B | EDGE_C);
        break;
    case GL_QUADS:
        for (int i = 0; i + 3 < count; i += 4) {
            const struct vertex *a = V(i), *b = V(i + 1), *c = V(i + 2), *d = V(i + 3);
            int edges = own_edges(a, b, c), more = own_edges(a, c, d);
            draw_triangle(a, b, c, d, edges & ~EDGE_C);
            draw_triangle(a, c, d, d, more & ~EDGE_A);
        }
        break;
    case GL_QUAD_STRIP:
        for (int i = 0; i + 3 < count; i += 2) {
            const struct vertex *a = V(i), *b = V(i + 1), *c = V(i + 3), *d = V(i + 2);
            draw_triangle(a, b, c, c, EDGE_A | EDGE_B);
            draw_triangle(a, c, d, c, EDGE_B | EDGE_C);
        }
        break;
    case GL_POLYGON:
        for (int i = 1; i + 1 < count; i++) {
            const struct vertex *a = V(0), *b = V(i), *c = V(i + 1);
            int edges = own_edges(a, b, c);
            if (i > 1)
                edges &= ~EDGE_A;
            if (i + 2 < count)
                edges &= ~EDGE_C;
            draw_triangle(a, b, c, a, edges);
        }
        break;
    }
#undef V
}
