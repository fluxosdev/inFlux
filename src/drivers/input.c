#include "drivers/input.h"

#include <stdint.h>

#include "drivers/console.h"
#include "drivers/display.h"
#include "drivers/screen.h"
#include "proc/spinlock.h"

static struct spinlock lock; /* protects the position */
static int pointer_x, pointer_y;

void input_typed(const char *text, size_t length)
{
    if (!display_typed(text, length))
        console_input(console_main(), text, length);
}

static int limit(int value, unsigned size)
{
    return value < 0 || size == 0 ? 0 : value < (int)size ? value : (int)size - 1;
}

/* Several mice share the pointer. */
static void move_to(int x, int y, unsigned buttons, int wheel)
{
    pointer_x = limit(x, screen_width());
    pointer_y = limit(y, screen_height());
    display_pointer(pointer_x, pointer_y, buttons, wheel);
}

void input_center_pointer(void)
{
    uint64_t flags = spin_lock(&lock);
    pointer_x = screen_width() / 2;
    pointer_y = screen_height() / 2;
    spin_unlock(&lock, flags);
}

void input_limit_pointer(void)
{
    uint64_t flags = spin_lock(&lock);
    pointer_x = limit(pointer_x, screen_width());
    pointer_y = limit(pointer_y, screen_height());
    spin_unlock(&lock, flags);
}

void input_mouse_moved(int x, int y, unsigned buttons, int wheel)
{
    uint64_t flags = spin_lock(&lock);
    move_to(pointer_x + x, pointer_y + y, buttons, wheel);
    spin_unlock(&lock, flags);
}

void input_mouse_placed(unsigned x, unsigned y, unsigned buttons, int wheel)
{
    uint64_t flags = spin_lock(&lock);
    move_to((int)((uint64_t)x * screen_width() / (INPUT_POSITION_MAX + 1)),
            (int)((uint64_t)y * screen_height() / (INPUT_POSITION_MAX + 1)), buttons, wheel);
    spin_unlock(&lock, flags);
}
