#include <gui.h>

/* Access to the colours in a row, for programs that calculate them one by one. */

#define MAX_WIDTH 8192 /* of a window */

static uint32_t colours[MAX_WIDTH], before[MAX_WIDTH];
static uint32_t *target;
static int row_width;

uint32_t *row_start(int x, int y, int width)
{
    int scale = drawn_scale();
    target = drawn_pixels(x, y);
    if (scale == 1)
        return target;
    row_width = width < MAX_WIDTH ? width : MAX_WIDTH;
    for (int i = 0; i < row_width; i++)
        colours[i] = before[i] = target[i * scale];
    return colours;
}

void row_end(void)
{
    int scale = drawn_scale(), stride = drawn_stride();
    if (scale == 1)
        return;
    /* What has not been changed can have more details than there are in the row. */
    for (int i = 0; i < row_width; i++) {
        if (colours[i] == before[i])
            continue;
        for (int down = 0; down < scale; down++) {
            for (int across = 0; across < scale; across++)
                target[(size_t)down * (size_t)stride + (size_t)(i * scale + across)] = colours[i];
        }
    }
}
