#include <GL/gl.h>
#include <gl_context.h>
#include <gui.h>

#include "scenes.h"

/*
 * gltest: draw some pictures with GL and check them. Without a graphics card, only some pixels are
 * looked at, whose colours are known. With one, it draws everything as well, and its pictures have
 * to look like those of the processor.
 *
 * gltest -w: show the pictures in a window, those of the processor on the left, and those of the
 * card on the right.
 */

#define PIXELS (SCENE_SIZE * SCENE_SIZE)

/* A difference that is only due to rounding. */
#define MAX_DIFFERENCE 6

static int difference(uint32_t a, uint32_t b)
{
    int largest = 0;
    for (int shift = 0; shift < 32; shift += 8) {
        int d = (int)(a >> shift & 0xFF) - (int)(b >> shift & 0xFF);
        d = d < 0 ? -d : d;
        largest = d > largest ? d : largest;
    }
    return largest;
}

/* Draw a scene and copy the image. Returns 0, or an error. */
static int draw(const struct scene *scene, enum gl_renderer renderer, uint32_t *result)
{
    int error = gl_start(SCENE_SIZE, SCENE_SIZE, renderer);
    if (error != 0)
        return error;
    scene->draw();
    const uint32_t *image = gl_image();
    GLenum gl_error = glGetError();
    if (!image || gl_card_failed() || gl_error != GL_NO_ERROR)
        error = -EIO;
    else
        memcpy(result, image, PIXELS * sizeof(*result));
    gl_stop();
    return error;
}

/* --- Checking -------------------------------------------------------------- */

static bool check_probes(const struct scene *scene, const uint32_t *image)
{
    bool is_right = true;
    for (int i = 0; i < scene->probe_count; i++) {
        int x = scene->probes[i].x, y = scene->probes[i].y;
        uint32_t colour = image[(SCENE_SIZE - 1 - y) * SCENE_SIZE + x] & 0xFFFFFF;
        if (difference(colour, scene->probes[i].colour) > MAX_DIFFERENCE) {
            printf("  the pixel at %d, %d is %06x instead of %06x\n", x, y, colour,
                   scene->probes[i].colour);
            is_right = false;
        }
    }
    return is_right;
}

/* Compare the images of the processor and the card. */
static bool check_card(const struct scene *scene, const uint32_t *image, const uint32_t *other)
{
    int count = 0, largest = 0, first = -1;
    for (int i = 0; i < PIXELS; i++) {
        int d = difference(image[i], other[i]);
        if (d <= MAX_DIFFERENCE)
            continue;
        if (first < 0)
            first = i;
        largest = d > largest ? d : largest;
        count++;
    }
    if (count * 1000 <= scene->tolerance * PIXELS)
        return true;
    printf("  %d pixels differ by up to %d, such as the one at %d, %d: %08x instead of %08x\n",
           count, largest, first % SCENE_SIZE, SCENE_SIZE - 1 - first / SCENE_SIZE, other[first],
           image[first]);
    return false;
}

/* Get the name of the card, or an empty string if there is none. */
static bool find_card(char *name, size_t size)
{
    int error = gl_start(1, 1, GL_CARD);
    name[0] = '\0';
    if (error == 0) {
        snprintf(name, size, "%s", (const char *)glGetString(GL_RENDERER));
        gl_stop();
    } else if (error != -ENODEV) {
        complain("gltest", "the graphics card", error);
        return false;
    }
    return true;
}

static int run_checks(void)
{
    static uint32_t image[PIXELS], other[PIXELS];
    char card[80];
    if (!find_card(card, sizeof(card)))
        return 1;
    if (card[0])
        printf("Comparing %s with the processor\n", card);
    else
        printf("There is no graphics card that can be used, so this checks the processor\n");

    int failed = 0;
    for (int i = 0; i < scene_count; i++) {
        const struct scene *scene = &scenes[i];
        int error = draw(scene, GL_PROCESSOR, image);
        bool is_right = error == 0 && check_probes(scene, image);
        if (is_right && card[0]) {
            error = draw(scene, GL_CARD, other);
            is_right = error == 0 && check_card(scene, image, other);
        }
        if (error != 0)
            complain("gltest", scene->name, error);
        printf("%s: %s\n", scene->name, is_right ? "ok" : "FAILED");
        failed += !is_right;
    }
    if (failed > 0) {
        printf("%d of %d have failed\n", failed, scene_count);
        return 1;
    }
    printf("All %d are right\n", scene_count);
    return 0;
}

/* --- Showing --------------------------------------------------------------- */

#define GAP 8

static struct window window;
static int shown;
static uint32_t images[2][PIXELS];

static void show(int number)
{
    shown = (number + scene_count) % scene_count;
    for (int i = 0; i < 2; i++)
        if (draw(&scenes[shown], i == 0 ? GL_PROCESSOR : GL_CARD, images[i]) != 0)
            memset(images[i], 0, sizeof(images[i]));
    char title[64];
    snprintf(title, sizeof(title), "%d of %d: %s", shown + 1, scene_count, scenes[shown].name);
    window_set_title(&window, title);
    window_changed(&window);
}

static void draw_window(struct window *drawn, int width, int height)
{
    (void)drawn;
    fill(0, 0, width, height, COLOUR_FACE);
    draw_pixels(images[0], SCENE_SIZE, SCENE_SIZE);
    draw_moved(SCENE_SIZE + GAP, 0);
    draw_pixels(images[1], SCENE_SIZE, SCENE_SIZE);
}

static void handle_key(struct window *target, const struct key *key)
{
    if (key->code == KEY_ESCAPE)
        window_close(target);
    else if (key->code == KEY_LEFT || key->code == KEY_BACKSPACE)
        show(shown - 1);
    else if (key->code == KEY_RIGHT || key->code == ' ' || key->code == KEY_ENTER)
        show(shown + 1);
}

static void handle_pointer(struct window *target, const struct pointer *pointer)
{
    (void)target;
    if (pointer->action == POINTER_PRESSED)
        show(shown + (pointer->x < SCENE_SIZE ? -1 : 1));
}

static void handle_closed(struct window *target)
{
    (void)target;
}

static int show_all(void)
{
    static const struct window_type type = {
        .draw = draw_window,
        .key = handle_key,
        .pointer = handle_pointer,
        .closed = handle_closed,
    };
    gui_start("gltest");
    window_open(&window, &type, 2 * SCENE_SIZE + GAP, SCENE_SIZE, "gltest", NULL);
    show(0);
    gui_run(&(struct application){ 0 });
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 1)
        return run_checks();
    if (argc == 2 && strcmp(argv[1], "-w") == 0)
        return show_all();
    fdprintf(STDERR, "usage: gltest [-w]\n");
    return 2;
}
