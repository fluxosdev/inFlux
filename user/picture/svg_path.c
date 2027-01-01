#include "svg.h"

/* The shapes in SVG files as lines. Curves become many short ones. */

#define TOLERANCE 0.08f /* in pixels: how far a line may be away from the curve */
#define MAX_STEPS 256   /* lines for one curve */

/* --- Lines --------------------------------------------------------------------- */

void svg_path_clear(struct svg_path *path, float scale)
{
    path->count = path->part_count = 0;
    path->scale = scale;
}

static void add_point(struct svg_path *path, float x, float y, bool is_corner)
{
    if (path->count == path->room) {
        size_t room = path->room ? 2 * path->room : 256;
        path->points = svg_grow(path->points, path->count * sizeof(*path->points),
                                room * sizeof(*path->points));
        path->corners = svg_grow(path->corners, path->count * sizeof(*path->corners),
                                 room * sizeof(*path->corners));
        path->room = room;
    }
    path->points[path->count] = (struct svg_point){ x, y };
    path->corners[path->count++] = is_corner;
}

void svg_move_to(struct svg_path *path, float x, float y)
{
    struct svg_part *last = path->part_count ? &path->parts[path->part_count - 1] : NULL;
    if (last && last->start + 1 == path->count && !last->is_closed) { /* it has no lines */
        path->count--;
        path->part_count--;
    }
    if (path->part_count == path->part_room) {
        size_t room = path->part_room ? 2 * path->part_room : 32;
        path->parts = svg_grow(path->parts, path->part_count * sizeof(*path->parts),
                               room * sizeof(*path->parts));
        path->part_room = room;
    }
    path->parts[path->part_count++] = (struct svg_part){ path->count, false };
    add_point(path, x, y, true);
}

void svg_line_to(struct svg_path *path, float x, float y)
{
    add_point(path, x, y, true);
}

void svg_close(struct svg_path *path)
{
    if (path->part_count > 0)
        path->parts[path->part_count - 1].is_closed = true;
}

size_t svg_part_end(const struct svg_path *path, size_t part)
{
    return part + 1 < path->part_count ? path->parts[part + 1].start : path->count;
}

static float length_of(float x, float y)
{
    return sqrtf(x * x + y * y);
}

/* A curve from the last point to `to`, which is pulled towards two others. */
static void curve_to(struct svg_path *path, struct svg_point a, struct svg_point b,
                     struct svg_point to)
{
    struct svg_point from = path->points[path->count - 1];
    float bend = length_of(from.x - 2 * a.x + b.x, from.y - 2 * a.y + b.y);
    float other = length_of(a.x - 2 * b.x + to.x, a.y - 2 * b.y + to.y);
    bend = (other > bend ? other : bend) * path->scale;
    float wanted = sqrtf(0.75f * bend / TOLERANCE);
    int steps = !(wanted < MAX_STEPS) ? MAX_STEPS : (int)wanted + 1;
    for (int i = 1; i < steps; i++) {
        float t = (float)i / (float)steps, u = 1 - t;
        float p = u * u * u, q = 3 * u * u * t, r = 3 * u * t * t, s = t * t * t;
        add_point(path, p * from.x + q * a.x + r * b.x + s * to.x,
                  p * from.y + q * a.y + r * b.y + s * to.y, false);
    }
    add_point(path, to.x, to.y, true);
}

/* How many lines are needed for a part of a circle. */
static int arc_steps(float radius, float angle, float scale)
{
    radius *= scale;
    float step = radius > TOLERANCE ? 2 * acosf(1 - TOLERANCE / radius) : 1;
    step = step > 0.8f ? 0.8f : step;
    float wanted = fabsf(angle) / step;
    return !(wanted < MAX_STEPS) ? MAX_STEPS : (int)wanted + 1;
}

/* A part of an ellipse: from an angle on, for another angle. The path has its first point
 * already. */
static void arc(struct svg_path *path, struct svg_point centre, float rx, float ry, float turn,
                float from, float angle, struct svg_point to)
{
    int steps = arc_steps(rx > ry ? rx : ry, angle, path->scale);
    float sine = sinf(turn), cosine = cosf(turn);
    for (int i = 1; i < steps; i++) {
        float at = from + angle * (float)i / (float)steps;
        float x = rx * cosf(at), y = ry * sinf(at);
        add_point(path, centre.x + cosine * x - sine * y, centre.y + sine * x + cosine * y, false);
    }
    add_point(path, to.x, to.y, true);
}

/* The same as it is in files: with the points at both ends, but without the centre. */
static void arc_to(struct svg_path *path, float rx, float ry, float turn, bool is_large,
                   bool is_clockwise, struct svg_point to)
{
    struct svg_point from = path->points[path->count - 1];
    rx = fabsf(rx);
    ry = fabsf(ry);
    if (!(rx > 0) || !(ry > 0) || (from.x == to.x && from.y == to.y)) {
        if (from.x != to.x || from.y != to.y)
            add_point(path, to.x, to.y, true);
        return;
    }
    turn *= (float)(M_PI / 180);
    double sine = sin(turn), cosine = cos(turn);
    double dx = ((double)from.x - to.x) / 2, dy = ((double)from.y - to.y) / 2;
    double x = (cosine * dx + sine * dy) / rx, y = (cosine * dy - sine * dx) / ry;
    double distance = x * x + y * y;
    if (distance > 1) { /* it is too small to reach the end */
        rx *= (float)sqrt(distance);
        ry *= (float)sqrt(distance);
        x /= sqrt(distance);
        y /= sqrt(distance);
        distance = 1;
    }
    double side = distance > 0 ? sqrt((1 - distance) / distance) : 0;
    if (is_large == is_clockwise)
        side = -side;
    double cx = side * y, cy = -side * x; /* on a circle with radius 1 */
    double start = atan2(y - cy, x - cx), end = atan2(-y - cy, -x - cx), angle = end - start;
    if (is_clockwise && angle < 0)
        angle += 2 * M_PI;
    else if (!is_clockwise && angle > 0)
        angle -= 2 * M_PI;
    struct svg_point centre = {
        (float)(cosine * cx * rx - sine * cy * ry + ((double)from.x + to.x) / 2),
        (float)(sine * cx * rx + cosine * cy * ry + ((double)from.y + to.y) / 2),
    };
    arc(path, centre, rx, ry, turn, (float)start, (float)angle, to);
}

/* --- Shapes ------------------------------------------------------------------------ */

/* Read a 0 or 1, after which there can be a number without a space. */
static bool read_flag(struct svg_text *rest, float *flag)
{
    while (rest->length > 0 && (svg_is_blank(rest->start[0]) || rest->start[0] == ','))
        rest->start++, rest->length--;
    if (rest->length == 0 || (rest->start[0] != '0' && rest->start[0] != '1'))
        return false;
    *flag = (float)(rest->start[0] - '0');
    rest->start++, rest->length--;
    return true;
}

static bool read_numbers(struct svg_text *rest, char command, float *numbers, int count)
{
    for (int i = 0; i < count; i++) {
        bool is_flag = command == 'a' && (i == 3 || i == 4);
        if (is_flag ? !read_flag(rest, &numbers[i]) : !svg_number(rest, &numbers[i]))
            return false;
    }
    return true;
}

/* What is in the attribute `d`. It is drawn up to the first mistake. */
static void read_path(struct svg_path *path, struct svg_text text)
{
    static const char commands[] = "mlhvcsqtaz";
    static const uint8_t counts[] = { 2, 2, 1, 1, 6, 4, 4, 2, 7, 0 };
    struct svg_point at = { 0, 0 }, start = at, pull = at; /* the last point that a curve had */
    char command = 0, before = 0;
    bool is_relative = false, is_open = false;
    for (;;) {
        while (text.length > 0 && (svg_is_blank(text.start[0]) || text.start[0] == ','))
            text.start++, text.length--;
        if (text.length == 0)
            return;
        char c = svg_lower(text.start[0]);
        bool is_new = c >= 'a' && c <= 'z';
        if (is_new) {
            is_relative = c == text.start[0];
            command = c;
            text.start++, text.length--;
        } else if (command == 'm') {
            command = 'l'; /* more points after the first one */
        }
        int index = 0;
        while (commands[index] && commands[index] != command)
            index++;
        float n[7] = { 0 };
        if (!commands[index] || (command == 'z' && !is_new) || (!before && command != 'm') ||
            !read_numbers(&text, command, n, counts[index]))
            return;
        if (is_relative && command != 'a') {
            for (int i = 0; i < counts[index]; i++)
                n[i] += command == 'v' || (command != 'h' && i % 2) ? at.y : at.x;
        } else if (is_relative) {
            n[5] += at.x;
            n[6] += at.y;
        }
        if (command != 'm' && command != 'z' && !is_open) { /* it goes on after it was closed */
            svg_move_to(path, at.x, at.y);
            is_open = true;
        }
        struct svg_point to = at, next = at;
        struct svg_point mirrored = { 2 * at.x - pull.x, 2 * at.y - pull.y };
        switch (command) {
        case 'm':
            to = start = (struct svg_point){ n[0], n[1] };
            svg_move_to(path, to.x, to.y);
            is_open = true;
            break;
        case 'z':
            if (is_open)
                svg_close(path);
            to = start;
            is_open = false;
            break;
        case 'l':
        case 'h':
        case 'v':
            to = (struct svg_point){ command == 'v' ? at.x : n[0],
                                     command == 'h' ? at.y : n[command == 'v' ? 0 : 1] };
            svg_line_to(path, to.x, to.y);
            break;
        case 'c':
        case 's': {
            const float *last = command == 'c' ? n + 2 : n;
            struct svg_point first = { n[0], n[1] };
            if (command == 's')
                first = before == 'c' || before == 's' ? mirrored : at;
            next = (struct svg_point){ last[0], last[1] };
            to = (struct svg_point){ last[2], last[3] };
            curve_to(path, first, next, to);
            break;
        }
        case 'q':
        case 't': {
            next = (struct svg_point){ n[0], n[1] };
            to = command == 'q' ? (struct svg_point){ n[2], n[3] } : next;
            if (command == 't')
                next = before == 'q' || before == 't' ? mirrored : at;
            struct svg_point a = { at.x + (next.x - at.x) * 2 / 3, at.y + (next.y - at.y) * 2 / 3 };
            struct svg_point b = { to.x + (next.x - to.x) * 2 / 3, to.y + (next.y - to.y) * 2 / 3 };
            curve_to(path, a, b, to);
            break;
        }
        case 'a':
            to = (struct svg_point){ n[5], n[6] };
            arc_to(path, n[0], n[1], n[2], n[3] != 0, n[4] != 0, to);
            break;
        }
        pull = command == 'c' || command == 's' || command == 'q' || command == 't' ? next : to;
        at = to;
        before = command;
    }
}

static void add_ellipse(struct svg_path *path, float x, float y, float rx, float ry)
{
    if (!(rx > 0) || !(ry > 0))
        return;
    struct svg_point centre = { x, y }, start = { x + rx, y };
    svg_move_to(path, start.x, start.y);
    arc(path, centre, rx, ry, 0, 0, (float)(2 * M_PI), start);
    path->count--; /* it is the first point again */
    svg_close(path);
}

static void add_rectangle(struct svg_path *path, float x, float y, float width, float height,
                          float rx, float ry)
{
    if (!(width > 0) || !(height > 0))
        return;
    rx = rx > width / 2 ? width / 2 : rx;
    ry = ry > height / 2 ? height / 2 : ry;
    float right = x + width, bottom = y + height, quarter = (float)M_PI_2;
    if (!(rx > 0) || !(ry > 0)) {
        svg_move_to(path, x, y);
        svg_line_to(path, right, y);
        svg_line_to(path, right, bottom);
        svg_line_to(path, x, bottom);
    } else {
        svg_move_to(path, x + rx, y);
        svg_line_to(path, right - rx, y);
        arc(path, (struct svg_point){ right - rx, y + ry }, rx, ry, 0, -quarter, quarter,
            (struct svg_point){ right, y + ry });
        svg_line_to(path, right, bottom - ry);
        arc(path, (struct svg_point){ right - rx, bottom - ry }, rx, ry, 0, 0, quarter,
            (struct svg_point){ right - rx, bottom });
        svg_line_to(path, x + rx, bottom);
        arc(path, (struct svg_point){ x + rx, bottom - ry }, rx, ry, 0, quarter, quarter,
            (struct svg_point){ x, bottom - ry });
        svg_line_to(path, x, y + ry);
        arc(path, (struct svg_point){ x + rx, y + ry }, rx, ry, 0, 2 * quarter, quarter,
            (struct svg_point){ x + rx, y });
    }
    svg_close(path);
}

bool svg_shape(struct svg_path *path, const struct svg_node *node, const struct svg_style *style,
               struct svg_view view)
{
    float x, y;
    switch (node->tag) {
    case SVG_PATH:
        read_path(path, svg_attribute(node, "d"));
        break;
    case SVG_RECT: {
        float rx = svg_size(node, "rx", style, view, SVG_ACROSS, -1);
        float ry = svg_size(node, "ry", style, view, SVG_DOWN, -1);
        rx = rx < 0 ? ry : rx;
        add_rectangle(path, svg_size(node, "x", style, view, SVG_ACROSS, 0),
                      svg_size(node, "y", style, view, SVG_DOWN, 0),
                      svg_size(node, "width", style, view, SVG_ACROSS, 0),
                      svg_size(node, "height", style, view, SVG_DOWN, 0), rx, ry < 0 ? rx : ry);
        break;
    }
    case SVG_CIRCLE:
    case SVG_ELLIPSE: {
        float rx = svg_size(node, node->tag == SVG_CIRCLE ? "r" : "rx", style, view,
                            node->tag == SVG_CIRCLE ? SVG_DIAGONAL : SVG_ACROSS, 0);
        add_ellipse(path, svg_size(node, "cx", style, view, SVG_ACROSS, 0),
                    svg_size(node, "cy", style, view, SVG_DOWN, 0), rx,
                    node->tag == SVG_CIRCLE ? rx : svg_size(node, "ry", style, view, SVG_DOWN, 0));
        break;
    }
    case SVG_LINE:
        svg_move_to(path, svg_size(node, "x1", style, view, SVG_ACROSS, 0),
                    svg_size(node, "y1", style, view, SVG_DOWN, 0));
        svg_line_to(path, svg_size(node, "x2", style, view, SVG_ACROSS, 0),
                    svg_size(node, "y2", style, view, SVG_DOWN, 0));
        break;
    case SVG_POLYGON:
    case SVG_POLYLINE: {
        struct svg_text points = svg_attribute(node, "points");
        while (svg_number(&points, &x) && svg_number(&points, &y)) {
            if (path->count == 0)
                svg_move_to(path, x, y);
            else
                svg_line_to(path, x, y);
        }
        if (node->tag == SVG_POLYGON)
            svg_close(path);
        break;
    }
    default:
        return false;
    }
    return path->count > 0;
}

bool svg_bounds(const struct svg_path *path, float *x, float *y, float *width, float *height)
{
    if (path->count == 0)
        return false;
    float left = path->points[0].x, right = left, top = path->points[0].y, bottom = top;
    for (size_t i = 1; i < path->count; i++) {
        left = fminf(left, path->points[i].x);
        right = fmaxf(right, path->points[i].x);
        top = fminf(top, path->points[i].y);
        bottom = fmaxf(bottom, path->points[i].y);
    }
    *x = left;
    *y = top;
    *width = right - left;
    *height = bottom - top;
    return true;
}

/* --- Filling and borders ------------------------------------------------------------- */

static struct svg_point move_point(struct svg_matrix m, float x, float y)
{
    return (struct svg_point){ m.a * x + m.c * y + m.e, m.b * x + m.d * y + m.f };
}

void svg_add_path(const struct svg_path *path, struct svg_matrix matrix)
{
    for (size_t part = 0; part < path->part_count; part++) {
        size_t start = path->parts[part].start, end = svg_part_end(path, part);
        struct svg_point first = move_point(matrix, path->points[start].x, path->points[start].y);
        struct svg_point last = first;
        for (size_t i = start + 1; i < end; i++) {
            struct svg_point next = move_point(matrix, path->points[i].x, path->points[i].y);
            svg_add_line(last, next);
            last = next;
        }
        svg_add_line(last, first);
    }
}

/* A border is put together from many pieces that overlap. */
struct pen {
    struct svg_matrix matrix;
    float radius; /* half of the width */
    int steps;    /* for the lines around a circle */
    const struct svg_style *style;
};

/* Add a piece. All have to go around in the same direction, so that they do not cancel each other
 * out. */
static void add_piece(const struct pen *pen, const struct svg_point *points, int count)
{
    struct svg_point moved[4];
    float size = 0;
    for (int i = 0; i < count; i++)
        moved[i] = move_point(pen->matrix, points[i].x, points[i].y);
    for (int i = 0; i < count; i++) {
        struct svg_point a = moved[i], b = moved[(i + 1) % count];
        size += (a.x - moved[0].x) * (b.y - moved[0].y) - (b.x - moved[0].x) * (a.y - moved[0].y);
    }
    for (int i = 0; i < count; i++) {
        struct svg_point a = moved[i], b = moved[(i + 1) % count];
        if (size > 0)
            svg_add_line(a, b);
        else
            svg_add_line(b, a);
    }
}

static void add_circle(const struct pen *pen, struct svg_point centre)
{
    bool is_mirrored = pen->matrix.a * pen->matrix.d < pen->matrix.b * pen->matrix.c;
    struct svg_point last = move_point(pen->matrix, centre.x + pen->radius, centre.y);
    for (int i = 1; i <= pen->steps; i++) {
        float angle = (float)(2 * M_PI) * (float)i / (float)pen->steps;
        struct svg_point next = move_point(pen->matrix, centre.x + pen->radius * cosf(angle),
                                           centre.y + pen->radius * sinf(angle));
        if (is_mirrored)
            svg_add_line(next, last);
        else
            svg_add_line(last, next);
        last = next;
    }
}

/* The direction from one point to another, with length 1. Returns false if they are the same. */
static bool direction_of(struct svg_point from, struct svg_point to, struct svg_point *direction)
{
    float x = to.x - from.x, y = to.y - from.y, length = length_of(x, y);
    if (!(length > 0) || !isfinite(length))
        return false;
    *direction = (struct svg_point){ x / length, y / length };
    return true;
}

/* Fill the gap at the outer side of a corner, where two lines with these directions meet. */
static void add_join(const struct pen *pen, struct svg_point at, struct svg_point in,
                     struct svg_point out, bool is_corner)
{
    float turn = in.x * out.y - in.y * out.x, same = in.x * out.x + in.y * out.y;
    if (fabsf(turn) < 1e-5f && same > 0)
        return;
    if (pen->style->join == SVG_JOIN_ROUND && is_corner) {
        add_circle(pen, at);
        return;
    }
    float side = turn > 0 ? -pen->radius : pen->radius; /* to the left or to the right */
    struct svg_point a = { at.x - in.y * side, at.y + in.x * side };
    struct svg_point b = { at.x - out.y * side, at.y + out.x * side };
    struct svg_point points[4] = { at, a, b };
    /* The length of the tip, divided by the width, is 1 / cos(half of the angle). */
    float half = (1 + same) / 2, limit = pen->style->miter_limit;
    if (half > 1e-6f && 1 / half <= limit * limit &&
        (pen->style->join == SVG_JOIN_MITER || !is_corner)) {
        struct svg_point middle = { (a.x + b.x) / 2 - at.x, (a.y + b.y) / 2 - at.y };
        points[2] = (struct svg_point){ at.x + middle.x / half, at.y + middle.y / half };
        points[3] = b;
        add_piece(pen, points, 4);
    } else {
        add_piece(pen, points, 3);
    }
}

/* A line from one point to another, which can be longer at both ends. */
static void add_segment(const struct pen *pen, struct svg_point from, struct svg_point to,
                        struct svg_point direction, float before, float after)
{
    float x = -direction.y * pen->radius, y = direction.x * pen->radius;
    from.x -= direction.x * before;
    from.y -= direction.y * before;
    to.x += direction.x * after;
    to.y += direction.y * after;
    struct svg_point points[4] = { { from.x + x, from.y + y }, { to.x + x, to.y + y },
                                   { to.x - x, to.y - y }, { from.x - x, from.y - y } };
    add_piece(pen, points, 4);
}

static void add_cap(const struct pen *pen, struct svg_point at, struct svg_point direction)
{
    if (pen->style->cap == SVG_CAP_ROUND)
        add_circle(pen, at);
    else if (pen->style->cap == SVG_CAP_SQUARE)
        add_segment(pen, at, at, direction, 0, pen->radius);
}

/* The border of a part that is drawn without a gap. */
static void stroke_part(const struct pen *pen, const struct svg_point *points, const bool *corners,
                        size_t count, bool is_closed)
{
    struct svg_point first = { 0 }, last = { 0 }, direction;
    size_t at = 0; /* the end of what has been drawn */
    bool has_lines = false;
    for (size_t i = 1; i < count + is_closed; i++) {
        size_t next = i % count;
        if (!direction_of(points[at], points[next], &direction))
            continue;
        add_segment(pen, points[at], points[next], direction, 0, 0);
        if (has_lines)
            add_join(pen, points[at], last, direction, corners[at]);
        else
            first = direction;
        has_lines = true;
        last = direction;
        at = next;
    }
    if (!has_lines) { /* only the ends can be seen of a line without a length */
        direction = (struct svg_point){ 1, 0 };
        if (pen->style->cap == SVG_CAP_SQUARE)
            add_segment(pen, points[0], points[0], direction, pen->radius, pen->radius);
        else if (pen->style->cap == SVG_CAP_ROUND)
            add_circle(pen, points[0]);
    } else if (is_closed) {
        add_join(pen, points[0], last, first, true);
    } else {
        add_cap(pen, points[0], (struct svg_point){ -first.x, -first.y });
        add_cap(pen, points[at], last);
    }
}

#define MAX_DASHES 32
#define MAX_PIECES 100000 /* of all lines of a path */

/* Read the lengths of the dashes and the gaps. Returns how many there are, or 0 for none. */
static int read_dashes(const struct svg_style *style, struct svg_view view, float *dashes,
                       float *sum)
{
    struct svg_text rest = style->dashes;
    int count = 0;
    *sum = 0;
    while (rest.length > 0 && count < MAX_DASHES) {
        while (rest.length > 0 && (svg_is_blank(rest.start[0]) || rest.start[0] == ','))
            rest.start++, rest.length--;
        struct svg_text word = { rest.start, 0 };
        while (word.length < rest.length && !svg_is_blank(rest.start[word.length]) &&
               rest.start[word.length] != ',')
            word.length++;
        rest.start += word.length;
        rest.length -= word.length;
        if (word.length == 0)
            break;
        if (!svg_length(word, style, view, SVG_DIAGONAL, &dashes[count]) || dashes[count] < 0)
            return 0;
        *sum += dashes[count++];
    }
    if (count % 2 && count <= MAX_DASHES / 2) { /* the other way round after the first time */
        memcpy(dashes + count, dashes, (size_t)count * sizeof(*dashes));
        count *= 2;
        *sum *= 2;
    }
    return *sum > 0 && count % 2 == 0 ? count : 0;
}

static void stroke_dashes(const struct pen *pen, const struct svg_path *path, size_t part,
                          const float *dashes, int count, float sum, int *pieces)
{
    static struct svg_path dash; /* the current one */
    size_t start = path->parts[part].start, end = svg_part_end(path, part);
    bool is_closed = path->parts[part].is_closed;
    float at = fmodf(pen->style->dash_offset, sum);
    at += at < 0 ? sum : 0;
    int index = 0;
    /* One without a length is a dot if the ends are round. */
    while (index < count - 1 && at >= dashes[index] && (at > 0 || dashes[index] > 0))
        at -= dashes[index++];
    float left = dashes[index] - at;
    dash = (struct svg_path){ 0 };
    if (index % 2 == 0)
        svg_move_to(&dash, path->points[start].x, path->points[start].y);
    for (size_t i = start + 1; i < end + is_closed && *pieces < MAX_PIECES; i++) {
        struct svg_point from = path->points[i - 1], to = path->points[i < end ? i : start];
        float length = length_of(to.x - from.x, to.y - from.y), done = 0;
        if (!isfinite(length))
            break;
        while (length - done > left && *pieces < MAX_PIECES) {
            done += left;
            float x = from.x + (to.x - from.x) * done / length;
            float y = from.y + (to.y - from.y) * done / length;
            if (index % 2 == 0) {
                svg_line_to(&dash, x, y);
                stroke_part(pen, dash.points, dash.corners, dash.count, false);
                ++*pieces;
            }
            index = (index + 1) % count;
            left = dashes[index];
            if (index % 2 == 0) {
                svg_path_clear(&dash, 1);
                svg_move_to(&dash, x, y);
            }
        }
        left -= length - done;
        if (index % 2 == 0)
            add_point(&dash, to.x, to.y, i < end ? path->corners[i] : true);
    }
    if (index % 2 == 0 && dash.count > 0)
        stroke_part(pen, dash.points, dash.corners, dash.count, false);
    svg_free(dash.points);
    svg_free(dash.corners);
    svg_free(dash.parts);
}

void svg_add_stroke(const struct svg_path *path, const struct svg_style *style,
                    struct svg_view view, struct svg_matrix matrix)
{
    struct pen pen = { matrix, style->stroke_width / 2, 0, style };
    float dashes[MAX_DASHES], sum;
    int count = read_dashes(style, view, dashes, &sum), pieces = 0;
    if (!(pen.radius > 0))
        return;
    pen.steps = arc_steps(pen.radius, (float)(2 * M_PI), svg_scale(matrix));
    for (size_t part = 0; part < path->part_count; part++) {
        size_t start = path->parts[part].start, end = svg_part_end(path, part);
        if (count > 0 && sum * svg_scale(matrix) > 0.1f) /* others are too small to be seen */
            stroke_dashes(&pen, path, part, dashes, count, sum, &pieces);
        else
            stroke_part(&pen, path->points + start, path->corners + start, end - start,
                        path->parts[part].is_closed);
    }
}
