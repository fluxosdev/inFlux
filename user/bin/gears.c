#include <GL/glu.h>
#include <gl_context.h>
#include <gui.h>
#include <math.h>

/*
 * gears [-s]
 *
 * Three gears that turn each other, drawn with GL. The mouse or the arrow keys turn the view, and
 * the space bar stops everything. With -s, the processor draws them even if there is a graphics
 * card that can.
 */

#define START_SIZE     320
#define FRAME_INTERVAL 16   /* milliseconds, so about 60 images a second */
#define SPEED          60.0 /* degrees a second, for the large gear */

#define GEARS 3

/* Two gears fit together if their teeth have the same size, so the radius follows from how many
 * there are. */
#define MODULE       0.2 /* the radius of the middle of the teeth is half of this for each tooth */
#define TOOTH_HEIGHT 0.36

static const struct gear {
    int teeth;
    double hole, width;
    double x, y;
    double start; /* where the first tooth is, in degrees, so that they do not collide */
    GLfloat colour[4];
} gears[GEARS] = {
    { 40, 1.6, 0.9, -2.4, -1.6, 0, { 0.80f, 0.12f, 0.08f, 1 } },
    { 20, 0.7, 1.6, 3.6, -1.6, 9, { 0.10f, 0.65f, 0.20f, 1 } },
    { 20, 1.2, 0.6, -2.4, 4.4, 0, { 0.20f, 0.30f, 0.95f, 1 } },
};

static struct window window;
static GLuint lists; /* one for each gear */
static const uint32_t *image;
static int image_width, image_height;
static bool uses_processor;

static double turned; /* degrees, by the large gear */
static uint64_t last_time;
static bool is_stopped;
static float view_x = 20, view_y = 30;

static bool is_dragging;
static int drag_x, drag_y;

static int frames; /* since the title has been changed */
static uint64_t frames_start;

/* --- Gears ----------------------------------------------------------------- */

/* A place on the outline of a gear. There are four for each tooth: up its side, along the top, down
 * the other side, and along the gap. */
static void find_outline(const struct gear *gear, int number, double *x, double *y)
{
    static const double places[4] = { -0.27, -0.12, 0.12, 0.27 }; /* in teeth */
    int part = number & 3;
    double middle = gear->teeth * MODULE / 2;
    double radius = part == 1 || part == 2 ? middle + TOOTH_HEIGHT / 2 : middle - TOOTH_HEIGHT / 2;
    double angle = 2 * M_PI * ((number >> 2) + places[part]) / gear->teeth;
    *x = radius * cos(angle);
    *y = radius * sin(angle);
}

/* The front or the back, which are flat. It consists of a ring, and a part for each tooth. */
static void draw_side(const struct gear *gear, double z, bool is_front)
{
    glNormal3d(0, 0, is_front ? 1 : -1);
    glBegin(GL_QUAD_STRIP);
    for (int i = 0; i <= 4 * gear->teeth; i++) {
        double x, y;
        find_outline(gear, i, &x, &y);
        double angle = atan2(y, x), root = gear->teeth * MODULE / 2 - TOOTH_HEIGHT / 2;
        double inner = gear->hole, outer = root;
        /* Both sides have to be the right way round. */
        for (int j = 0; j < 2; j++) {
            double radius = (j == 0) == is_front ? inner : outer;
            glVertex3d(radius * cos(angle), radius * sin(angle), z);
        }
    }
    glEnd();
    glBegin(GL_QUADS);
    for (int i = 0; i < 4 * gear->teeth; i += 4) {
        for (int j = 0; j < 4; j++) {
            double x, y;
            find_outline(gear, i + (is_front ? j : 3 - j), &x, &y);
            glVertex3d(x, y, z);
        }
    }
    glEnd();
}

static void draw_gear(const struct gear *gear)
{
    static const GLfloat shine[4] = { 0.6f, 0.6f, 0.6f, 1 };
    double front = gear->width / 2, back = -front;
    glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, gear->colour);
    glMaterialfv(GL_FRONT, GL_SPECULAR, shine);
    glMaterialf(GL_FRONT, GL_SHININESS, 32);

    glShadeModel(GL_FLAT);
    draw_side(gear, front, true);
    draw_side(gear, back, false);

    /* The teeth from outside. */
    glBegin(GL_QUADS);
    for (int i = 0; i < 4 * gear->teeth; i++) {
        double x1, y1, x2, y2;
        find_outline(gear, i, &x1, &y1);
        find_outline(gear, i + 1, &x2, &y2);
        glNormal3d(y2 - y1, x1 - x2, 0);
        glVertex3d(x1, y1, back);
        glVertex3d(x2, y2, back);
        glVertex3d(x2, y2, front);
        glVertex3d(x1, y1, front);
    }
    glEnd();

    /* The hole, which looks round. */
    glShadeModel(GL_SMOOTH);
    glBegin(GL_QUAD_STRIP);
    for (int i = 0; i <= 2 * gear->teeth; i++) {
        double angle = M_PI * i / gear->teeth, x = cos(angle), y = sin(angle);
        glNormal3d(-x, -y, 0);
        glVertex3d(gear->hole * x, gear->hole * y, front);
        glVertex3d(gear->hole * x, gear->hole * y, back);
    }
    glEnd();
}

/* --- Images ---------------------------------------------------------------- */

static void set_up(void)
{
    static const GLfloat light[4] = { 3, 5, 8, 0 }, ambient[4] = { 0.35f, 0.35f, 0.35f, 1 };
    glLightfv(GL_LIGHT0, GL_POSITION, light);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, ambient);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_NORMALIZE);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    lists = glGenLists(GEARS);
    for (int i = 0; i < GEARS; i++) {
        glNewList(lists + (GLuint)i, GL_COMPILE);
        draw_gear(&gears[i]);
        glEndList();
    }
}

static void set_size(int width, int height)
{
    image = NULL;
    if (gl_resize(width, height) != 0)
        return;
    glViewport(0, 0, width, height);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    double aspect = (double)width / height, size = aspect < 1 ? 1 / aspect : 1;
    glFrustum(-aspect * size, aspect * size, -size, size, 4, 60);
    glMatrixMode(GL_MODELVIEW);
    image_width = width;
    image_height = height;
}

static void draw_gears(void)
{
    glClearColor(0.12f, 0.14f, 0.18f, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    glTranslatef(0, 0, -32);
    glRotatef(view_x, 1, 0, 0);
    glRotatef(view_y, 0, 1, 0);
    for (int i = 0; i < GEARS; i++) {
        glPushMatrix();
        glTranslated(gears[i].x, gears[i].y, 0);
        /* The other two turn the other way, and faster, as they have fewer teeth. */
        double ratio = i == 0 ? 1 : -(double)gears[0].teeth / gears[i].teeth;
        glRotated(turned * ratio + gears[i].start, 0, 0, 1);
        glCallList(lists + (GLuint)i);
        glPopMatrix();
    }
    image = gl_image();
}

static void next_frame(void)
{
    uint64_t now = uptime();
    if (!is_stopped)
        turned = fmod(turned + (double)(now - last_time) / 1000 * SPEED, 360);
    last_time = now;
    draw_gears();
    window_changed(&window);
    frames++;
}

/* Once a second. */
static void update_title(void)
{
    uint64_t now = uptime();
    if (now <= frames_start)
        return;
    char title[64];
    snprintf(title, sizeof(title), "Gears - %d images/s - %s",
             (int)((uint64_t)frames * 1000 / (now - frames_start)),
             (const char *)glGetString(GL_RENDERER));
    window_set_title(&window, title);
    frames = 0;
    frames_start = now;
}

/* --- The window ------------------------------------------------------------ */

static void draw_window(struct window *drawn, int width, int height)
{
    (void)drawn;
    if (image && width == image_width && height == image_height)
        draw_pixels(image, width, height);
    else
        fill(0, 0, width, height, COLOUR_OUTLINE);
}

static void turn_view(float x, float y)
{
    view_x = fmodf(view_x + x, 360);
    view_y = fmodf(view_y + y, 360);
}

static void handle_key(struct window *target, const struct key *key)
{
    switch (key->code) {
    case KEY_UP: turn_view(-5, 0); break;
    case KEY_DOWN: turn_view(5, 0); break;
    case KEY_LEFT: turn_view(0, -5); break;
    case KEY_RIGHT: turn_view(0, 5); break;
    case ' ': is_stopped = !is_stopped; break;
    case KEY_ESCAPE: window_close(target); break;
    }
}

static void handle_pointer(struct window *target, const struct pointer *pointer)
{
    (void)target;
    if (is_dragging && pointer->action != POINTER_LEFT)
        turn_view((float)(pointer->y - drag_y) / 2, (float)(pointer->x - drag_x) / 2);
    if (pointer->action == POINTER_PRESSED)
        is_dragging = true;
    else if (pointer->action == POINTER_RELEASED && !pointer->held)
        is_dragging = false;
    drag_x = pointer->x;
    drag_y = pointer->y;
}

static void handle_size(struct window *target, int width, int height)
{
    (void)target;
    set_size(width, height);
    if (image_width == width && image_height == height)
        draw_gears();
}

static void handle_closed(struct window *target)
{
    (void)target;
    gl_stop();
}

int main(int argc, char **argv)
{
    static const struct window_type type = {
        .draw = draw_window,
        .key = handle_key,
        .pointer = handle_pointer,
        .resized = handle_size,
        .closed = handle_closed,
        .min_width = 100,
        .min_height = 100,
        .max_width = 4096,
        .max_height = 4096,
    };
    if (argc == 2 && strcmp(argv[1], "-s") == 0) {
        uses_processor = true;
    } else if (argc > 1) {
        fdprintf(STDERR, "usage: gears [-s]\n");
        return 2;
    }
    gui_start("gears");
    int error = gl_start(START_SIZE, START_SIZE, uses_processor ? GL_PROCESSOR : GL_ANY_RENDERER);
    if (error != 0) {
        complain("gears", "the image", error);
        return 1;
    }
    set_up();
    set_size(START_SIZE, START_SIZE);
    last_time = frames_start = uptime();
    draw_gears();
    window_open(&window, &type, START_SIZE, START_SIZE, "Gears", NULL);
    gui_run(&(struct application){
        .update = update_title,
        .frame = next_frame,
        .frame_interval = FRAME_INTERVAL,
    });
    return 0;
}
