#include <gui.h>

/*
 * Minesweeper: minesweeper
 *
 * The classic mine-clearing puzzle game, drawn in the beveled style of the desktop. Mines are
 * placed after the first click so that the opening move is always safe.
 */

#define MENU_HEIGHT   20
#define OUTER_MARGIN  6
#define PANEL_GAP     6
#define HEADER_HEIGHT 38
#define HEADER_BEVEL  2
#define BOARD_BEVEL   3
#define CELL_SIZE     20
#define SMILEY_SIZE   26
#define LED_WIDTH     43
#define LED_HEIGHT    25

#define MAX_COLS 30
#define MAX_ROWS 16
#define MAX_CELLS (MAX_COLS * MAX_ROWS)

#define COLOUR_LED_BG  0x000000
#define COLOUR_LED_ON  0xFF0000
#define COLOUR_LED_OFF 0x480000
#define COLOUR_HIT_BG  0xFF0000
#define COLOUR_FLAG    0xFF0000
#define COLOUR_YELLOW  0xFFFF00

struct difficulty {
    const char *name;
    int cols;
    int rows;
    int mines;
};

static const struct difficulty difficulties[] = {
    { "Beginner",     9,  9, 10 },
    { "Intermediate", 16, 16, 40 },
    { "Expert",       30, 16, 99 },
};

#define DIFFICULTY_COUNT ((int)(sizeof(difficulties) / sizeof(difficulties[0])))

enum cell_mark {
    MARK_NONE,
    MARK_FLAG,
    MARK_QUESTION,
};

enum game_state {
    STATE_READY,   /* waiting for first reveal */
    STATE_PLAYING, /* timer running */
    STATE_WON,
    STATE_LOST,
};

struct cell {
    bool is_mine;
    bool is_revealed;
    bool is_hit; /* the mine(s) that ended the game */
    uint8_t mark;
    uint8_t adjacent;
};

struct board_layout {
    int width, height;
    struct area header;
    struct area mine_counter;
    struct area smiley;
    struct area timer;
    struct area board_frame;
    int board_x, board_y;
    struct area menu_game;
    struct area menu_help;
};

static struct window window_slots[2];
static int active_slot;
static struct window *main_window;

static int current_difficulty;
static int cols, rows, mine_count;
static bool use_marks;
static enum game_state state;
static int revealed_count;
static int flag_count;
static int elapsed_seconds;
static uint64_t start_time;
static uint64_t rng_state;

static struct cell grid[MAX_ROWS][MAX_COLS];
static struct board_layout layout;

/* Pointer interaction state */
static bool smiley_pressed, smiley_inside;
static bool left_down, right_down, middle_down;
static bool chording, skip_left_release;
static int press_x = -1, press_y = -1;
static int hovered_menu = -1; /* 0 = Game, 1 = Help */

/* --- Layout ---------------------------------------------------------------- */

static void compute_layout(void)
{
    int board_w = cols * CELL_SIZE;
    int board_h = rows * CELL_SIZE;
    int inner_w = 2 * BOARD_BEVEL + board_w;

    layout.width = 2 * OUTER_MARGIN + inner_w;
    layout.header = (struct area){ OUTER_MARGIN, MENU_HEIGHT + OUTER_MARGIN, inner_w,
                                   HEADER_HEIGHT };
    int led_y = layout.header.y + (HEADER_HEIGHT - LED_HEIGHT) / 2;
    layout.mine_counter = (struct area){ layout.header.x + 6, led_y, LED_WIDTH, LED_HEIGHT };
    layout.timer = (struct area){ layout.header.x + layout.header.width - 6 - LED_WIDTH, led_y,
                                  LED_WIDTH, LED_HEIGHT };
    layout.smiley = (struct area){ layout.header.x + (layout.header.width - SMILEY_SIZE) / 2,
                                   layout.header.y + (HEADER_HEIGHT - SMILEY_SIZE) / 2,
                                   SMILEY_SIZE, SMILEY_SIZE };

    layout.board_frame = (struct area){ OUTER_MARGIN,
                                        layout.header.y + HEADER_HEIGHT + PANEL_GAP, inner_w,
                                        2 * BOARD_BEVEL + board_h };
    layout.board_x = layout.board_frame.x + BOARD_BEVEL;
    layout.board_y = layout.board_frame.y + BOARD_BEVEL;
    layout.height = layout.board_frame.y + layout.board_frame.height + OUTER_MARGIN;

    int game_w = text_width(&font_regular, "Game", 4) + 12;
    int help_w = text_width(&font_regular, "Help", 4) + 12;
    layout.menu_game = (struct area){ 4, 1, game_w, MENU_HEIGHT - 2 };
    layout.menu_help = (struct area){ 4 + game_w + 2, 1, help_w, MENU_HEIGHT - 2 };
}

static struct area cell_area(int cx, int cy)
{
    return (struct area){ layout.board_x + cx * CELL_SIZE, layout.board_y + cy * CELL_SIZE,
                          CELL_SIZE, CELL_SIZE };
}

static bool cell_at(int px, int py, int *cx, int *cy)
{
    if (px < layout.board_x || py < layout.board_y)
        return false;
    int x = (px - layout.board_x) / CELL_SIZE;
    int y = (py - layout.board_y) / CELL_SIZE;
    if (x < 0 || x >= cols || y < 0 || y >= rows)
        return false;
    *cx = x;
    *cy = y;
    return true;
}

static bool in_bounds(int x, int y)
{
    return x >= 0 && x < cols && y >= 0 && y < rows;
}

/* --- Randomness ------------------------------------------------------------ */

static void seed_rng(void)
{
    uint64_t seed = 0;
    if (random_bytes(&seed, sizeof(seed)) != 0 || seed == 0)
        seed = uptime() ^ ((uint64_t)(unsigned)getpid() << 32) ^ 0x9E3779B97F4A7C15ULL;
    rng_state = seed ? seed : 0xD1B54A32D192ED03ULL;
}

static uint64_t next_random(void)
{
    uint64_t x = rng_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    rng_state = x;
    return x * 2685821657736338717ULL;
}

/* --- Game logic ------------------------------------------------------------ */

static void reset_pointer_state(void)
{
    smiley_pressed = false;
    smiley_inside = false;
    left_down = false;
    right_down = false;
    middle_down = false;
    chording = false;
    skip_left_release = false;
    press_x = -1;
    press_y = -1;
}

static void start_new_game(void)
{
    cols = difficulties[current_difficulty].cols;
    rows = difficulties[current_difficulty].rows;
    mine_count = difficulties[current_difficulty].mines;
    memset(grid, 0, sizeof(grid));
    state = STATE_READY;
    revealed_count = 0;
    flag_count = 0;
    elapsed_seconds = 0;
    start_time = 0;
    reset_pointer_state();
    compute_layout();
    if (main_window)
        window_changed(main_window);
}

static int adjacent_flags(int cx, int cy)
{
    int count = 0;
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            int nx = cx + dx, ny = cy + dy;
            if ((dx != 0 || dy != 0) && in_bounds(nx, ny) && grid[ny][nx].mark == MARK_FLAG)
                count++;
        }
    }
    return count;
}

static bool is_near_safe(int x, int y, int safe_x, int safe_y)
{
    int dx = x - safe_x, dy = y - safe_y;
    return dx >= -1 && dx <= 1 && dy >= -1 && dy <= 1;
}

static void place_mines(int safe_x, int safe_y)
{
    int candidates[MAX_CELLS];
    int count = 0;
    int total = cols * rows;
    bool exclude_neighbors = (total - 9) >= mine_count;

    for (int y = 0; y < rows; y++) {
        for (int x = 0; x < cols; x++) {
            if (x == safe_x && y == safe_y)
                continue;
            if (exclude_neighbors && is_near_safe(x, y, safe_x, safe_y))
                continue;
            candidates[count++] = y * cols + x;
        }
    }

    for (int i = count - 1; i > 0; i--) {
        int j = (int)(next_random() % (uint64_t)(i + 1));
        int tmp = candidates[i];
        candidates[i] = candidates[j];
        candidates[j] = tmp;
    }

    for (int i = 0; i < mine_count && i < count; i++) {
        int idx = candidates[i];
        grid[idx / cols][idx % cols].is_mine = true;
    }

    for (int y = 0; y < rows; y++) {
        for (int x = 0; x < cols; x++) {
            if (grid[y][x].is_mine)
                continue;
            uint8_t adj = 0;
            for (int dy = -1; dy <= 1; dy++) {
                for (int dx = -1; dx <= 1; dx++) {
                    int nx = x + dx, ny = y + dy;
                    if ((dx != 0 || dy != 0) && in_bounds(nx, ny) && grid[ny][nx].is_mine)
                        adj++;
                }
            }
            grid[y][x].adjacent = adj;
        }
    }
}

static void mark_area_around(int cx, int cy)
{
    if (!main_window)
        return;
    int x0 = cx > 0 ? cx - 1 : 0;
    int y0 = cy > 0 ? cy - 1 : 0;
    int x1 = cx + 1 < cols ? cx + 1 : cols - 1;
    int y1 = cy + 1 < rows ? cy + 1 : rows - 1;
    struct area area = {
        layout.board_x + x0 * CELL_SIZE,
        layout.board_y + y0 * CELL_SIZE,
        (x1 - x0 + 1) * CELL_SIZE,
        (y1 - y0 + 1) * CELL_SIZE,
    };
    window_area_changed(main_window, area);
}

static void redraw_board(void)
{
    if (!main_window)
        return;
    window_area_changed(main_window, (struct area){ layout.board_x, layout.board_y,
                                                    cols * CELL_SIZE, rows * CELL_SIZE });
}

static void redraw_counter(void)
{
    if (main_window)
        window_area_changed(main_window, layout.mine_counter);
}

static void redraw_timer(void)
{
    if (main_window)
        window_area_changed(main_window, layout.timer);
}

static void redraw_smiley(void)
{
    if (main_window)
        window_area_changed(main_window, layout.smiley);
}

static void check_win(void)
{
    if (state != STATE_PLAYING)
        return;
    if (revealed_count != cols * rows - mine_count)
        return;
    state = STATE_WON;
    for (int y = 0; y < rows; y++) {
        for (int x = 0; x < cols; x++) {
            if (grid[y][x].is_mine && grid[y][x].mark != MARK_FLAG) {
                grid[y][x].mark = MARK_FLAG;
                flag_count++;
            }
        }
    }
    redraw_counter();
    redraw_smiley();
    redraw_board();
}

static void trigger_loss(void)
{
    state = STATE_LOST;
    redraw_smiley();
    redraw_board();
}

/* Iterative flood-fill reveal starting at (start_x, start_y). */
static void reveal_cell(int start_x, int start_y)
{
    if (!in_bounds(start_x, start_y))
        return;
    if (state == STATE_WON || state == STATE_LOST)
        return;
    struct cell *first = &grid[start_y][start_x];
    if (first->is_revealed || first->mark == MARK_FLAG)
        return;

    if (state == STATE_READY) {
        place_mines(start_x, start_y);
        state = STATE_PLAYING;
        start_time = uptime();
        elapsed_seconds = 0;
    }

    if (first->is_mine) {
        first->is_revealed = true;
        first->is_hit = true;
        trigger_loss();
        return;
    }

    uint16_t queue[MAX_CELLS];
    int head = 0, tail = 0;
    bool changed_many = false;

    first->is_revealed = true;
    first->mark = MARK_NONE;
    revealed_count++;
    if (first->adjacent == 0)
        queue[tail++] = (uint16_t)(start_y * cols + start_x);

    while (head < tail) {
        int idx = queue[head++];
        int cx = idx % cols, cy = idx / cols;
        changed_many = true;
        for (int dy = -1; dy <= 1; dy++) {
            for (int dx = -1; dx <= 1; dx++) {
                int nx = cx + dx, ny = cy + dy;
                if ((dx == 0 && dy == 0) || !in_bounds(nx, ny))
                    continue;
                struct cell *neighbor = &grid[ny][nx];
                if (neighbor->is_revealed || neighbor->is_mine || neighbor->mark == MARK_FLAG)
                    continue;
                neighbor->is_revealed = true;
                neighbor->mark = MARK_NONE;
                revealed_count++;
                if (neighbor->adjacent == 0)
                    queue[tail++] = (uint16_t)(ny * cols + nx);
            }
        }
    }

    if (changed_many)
        redraw_board();
    else if (main_window)
        window_area_changed(main_window, cell_area(start_x, start_y));
    check_win();
}

static void chord_cell(int cx, int cy)
{
    if (!in_bounds(cx, cy) || state != STATE_PLAYING)
        return;
    const struct cell *center = &grid[cy][cx];
    if (!center->is_revealed || center->adjacent == 0)
        return;
    if (adjacent_flags(cx, cy) != center->adjacent)
        return;

    bool hit_mine = false;
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            int nx = cx + dx, ny = cy + dy;
            if ((dx == 0 && dy == 0) || !in_bounds(nx, ny))
                continue;
            struct cell *neighbor = &grid[ny][nx];
            if (neighbor->is_revealed || neighbor->mark == MARK_FLAG)
                continue;
            if (neighbor->is_mine) {
                neighbor->is_revealed = true;
                neighbor->is_hit = true;
                hit_mine = true;
            }
        }
    }
    if (hit_mine) {
        trigger_loss();
        return;
    }
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            int nx = cx + dx, ny = cy + dy;
            if ((dx != 0 || dy != 0) && in_bounds(nx, ny))
                reveal_cell(nx, ny);
        }
    }
}

static void cycle_mark(int cx, int cy)
{
    if (!in_bounds(cx, cy))
        return;
    if (state != STATE_READY && state != STATE_PLAYING)
        return;
    struct cell *c = &grid[cy][cx];
    if (c->is_revealed)
        return;

    if (c->mark == MARK_NONE) {
        c->mark = MARK_FLAG;
        flag_count++;
    } else if (c->mark == MARK_FLAG) {
        flag_count--;
        c->mark = use_marks ? MARK_QUESTION : MARK_NONE;
    } else {
        c->mark = MARK_NONE;
    }

    if (main_window)
        window_area_changed(main_window, cell_area(cx, cy));
    redraw_counter();
}

/* --- Drawing helpers ------------------------------------------------------- */

static void draw_raised_thick(int x, int y, int width, int height, int thickness)
{
    for (int i = 0; i < thickness; i++)
        draw_raised(x + i, y + i, width - 2 * i, height - 2 * i);
}

static void draw_sunken_thick(int x, int y, int width, int height, int thickness)
{
    for (int i = 0; i < thickness; i++)
        draw_sunken(x + i, y + i, width - 2 * i, height - 2 * i);
}

/* Seven-segment digit bitmask: A(top), B(tr), C(br), D(bot), E(bl), F(tl), G(mid). */
static const uint8_t segment_masks[11] = {
    0x3F, /* 0 */
    0x06, /* 1 */
    0x5B, /* 2 */
    0x4F, /* 3 */
    0x66, /* 4 */
    0x6D, /* 5 */
    0x7D, /* 6 */
    0x07, /* 7 */
    0x7F, /* 8 */
    0x6F, /* 9 */
    0x40, /* - */
};

static void draw_led_digit(int x, int y, int glyph)
{
    uint8_t mask = segment_masks[glyph];
    uint32_t a = (mask & 0x01) ? COLOUR_LED_ON : COLOUR_LED_OFF;
    uint32_t b = (mask & 0x02) ? COLOUR_LED_ON : COLOUR_LED_OFF;
    uint32_t c = (mask & 0x04) ? COLOUR_LED_ON : COLOUR_LED_OFF;
    uint32_t d = (mask & 0x08) ? COLOUR_LED_ON : COLOUR_LED_OFF;
    uint32_t e = (mask & 0x10) ? COLOUR_LED_ON : COLOUR_LED_OFF;
    uint32_t f = (mask & 0x20) ? COLOUR_LED_ON : COLOUR_LED_OFF;
    uint32_t g = (mask & 0x40) ? COLOUR_LED_ON : COLOUR_LED_OFF;

    /* Horizontal segments (symmetric around y + 10 for 11x21 digit) */
    fill(x + 1, y,      9, 2, a);
    fill(x + 2, y + 2,  7, 1, a);
    fill(x + 1, y + 10, 9, 1, g);
    fill(x + 2, y + 9,  7, 3, g);
    fill(x + 1, y + 19, 9, 2, d);
    fill(x + 2, y + 18, 7, 1, d);
    /* Vertical segments */
    fill(x,     y + 1,  2, 8, f);
    fill(x + 2, y + 2,  1, 6, f);
    fill(x + 9, y + 1,  2, 8, b);
    fill(x + 8, y + 2,  1, 6, b);
    fill(x,     y + 12, 2, 8, e);
    fill(x + 2, y + 13, 1, 6, e);
    fill(x + 9, y + 12, 2, 8, c);
    fill(x + 8, y + 13, 1, 6, c);
}

static void draw_led_display(struct area area, int value)
{
    fill(area.x, area.y, area.width, area.height, COLOUR_LED_BG);
    draw_sunken(area.x, area.y, area.width, area.height);

    int glyphs[3];
    if (value < 0) {
        int mag = -value;
        if (mag > 99)
            mag = 99;
        glyphs[0] = 10; /* minus */
        glyphs[1] = (mag / 10) % 10;
        glyphs[2] = mag % 10;
    } else {
        if (value > 999)
            value = 999;
        glyphs[0] = (value / 100) % 10;
        glyphs[1] = (value / 10) % 10;
        glyphs[2] = value % 10;
    }

    int dx = area.x + 3;
    int dy = area.y + 2;
    for (int i = 0; i < 3; i++)
        draw_led_digit(dx + i * 13, dy, glyphs[i]);
}

static bool is_surprised(void)
{
    if (state != STATE_READY && state != STATE_PLAYING)
        return false;
    return (left_down || chording) && in_bounds(press_x, press_y);
}

static void draw_smiley(void)
{
    struct area a = layout.smiley;
    bool down = smiley_pressed && smiley_inside;

    fill(a.x, a.y, a.width, a.height, COLOUR_FACE);
    draw_outline(a.x, a.y, a.width, a.height, COLOUR_OUTLINE);
    if (down)
        draw_sunken(a.x + 1, a.y + 1, a.width - 2, a.height - 2);
    else
        draw_raised_thick(a.x + 1, a.y + 1, a.width - 2, a.height - 2, 2);

    static const char *const face_base[] = {
        "     XXXXXXX     ",
        "   XX#######XX   ",
        "  X###########X  ",
        " X#############X ",
        " X#############X ",
        "X###############X",
        "X###############X",
        "X###############X",
        "X###############X",
        "X###############X",
        "X###############X",
        "X###############X",
        " X#############X ",
        " X#############X ",
        "  X###########X  ",
        "   XX#######XX   ",
        "     XXXXXXX     ",
    };

    int fx = a.x + 4 + (down ? 1 : 0);
    int fy = a.y + 4 + (down ? 1 : 0);
    draw_pattern(fx, fy, face_base, 17, COLOUR_YELLOW);

    if (state == STATE_WON) {
        static const char *const glasses[] = {
            "  XXXXXXXXXXXXX  ",
            " XXXXXXXXXXXXXXX ",
            " XXXXXX   XXXXXX ",
            "  XXXX     XXXX  ",
        };
        draw_pattern(fx, fy + 5, glasses, 4, COLOUR_OUTLINE);
        /* Confident grin */
        static const char *const grin[] = {
            "    X       X    ",
            "     XXXXXXX     ",
        };
        draw_pattern(fx, fy + 11, grin, 2, COLOUR_OUTLINE);
    } else if (state == STATE_LOST) {
        static const char *const x_eyes[] = {
            "    X X   X X    ",
            "     X     X     ",
            "    X X   X X    ",
        };
        draw_pattern(fx, fy + 5, x_eyes, 3, COLOUR_OUTLINE);
        static const char *const frown[] = {
            "     XXXXXXX     ",
            "    X       X    ",
        };
        draw_pattern(fx, fy + 11, frown, 2, COLOUR_OUTLINE);
    } else if (is_surprised()) {
        static const char *const o_eyes[] = {
            "    XX     XX    ",
            "    XX     XX    ",
        };
        static const char *const o_mouth[] = {
            "       XXX       ",
            "      X   X      ",
            "      X   X      ",
            "       XXX       ",
        };
        draw_pattern(fx, fy + 5, o_eyes, 2, COLOUR_OUTLINE);
        draw_pattern(fx, fy + 10, o_mouth, 4, COLOUR_OUTLINE);
    } else {
        static const char *const eyes[] = {
            "     XX   XX     ",
            "     XX   XX     ",
        };
        static const char *const smile[] = {
            "    X       X    ",
            "     X     X     ",
            "      XXXXX      ",
        };
        draw_pattern(fx, fy + 5, eyes, 2, COLOUR_OUTLINE);
        draw_pattern(fx, fy + 11, smile, 3, COLOUR_OUTLINE);
    }
}

static const uint32_t number_colours[9] = {
    0x000000,
    0x0000FF, /* 1: blue */
    0x008000, /* 2: green */
    0xFF0000, /* 3: red */
    0x000080, /* 4: dark blue */
    0x800000, /* 5: maroon */
    0x008080, /* 6: teal */
    0x000000, /* 7: black */
    0x808080, /* 8: grey */
};

static const char *const digit_patterns[9][12] = {
    { NULL },
    { /* 1 */
        "     ##   ",
        "    ###   ",
        "   ####   ",
        "  ## ##   ",
        "     ##   ",
        "     ##   ",
        "     ##   ",
        "     ##   ",
        "     ##   ",
        "     ##   ",
        "  ######  ",
        "  ######  ",
    },
    { /* 2 */
        "  ######  ",
        " ######## ",
        " ##    ## ",
        "       ## ",
        "      ### ",
        "    ####  ",
        "   ####   ",
        "  ###     ",
        " ##       ",
        " ##       ",
        " ######## ",
        " ######## ",
    },
    { /* 3 */
        "  ######  ",
        " ######## ",
        " ##    ## ",
        "       ## ",
        "       ## ",
        "   #####  ",
        "   #####  ",
        "       ## ",
        "       ## ",
        " ##    ## ",
        " ######## ",
        "  ######  ",
    },
    { /* 4 */
        "      ##  ",
        "     ###  ",
        "    ####  ",
        "   ## ##  ",
        "  ##  ##  ",
        " ##   ##  ",
        " ######## ",
        " ######## ",
        "      ##  ",
        "      ##  ",
        "      ##  ",
        "      ##  ",
    },
    { /* 5 */
        " ######## ",
        " ######## ",
        " ##       ",
        " ##       ",
        " #######  ",
        " ######## ",
        "       ## ",
        "       ## ",
        "       ## ",
        " ##    ## ",
        " ######## ",
        "  ######  ",
    },
    { /* 6 */
        "   #####  ",
        "  ####### ",
        " ##       ",
        " ##       ",
        " #######  ",
        " ######## ",
        " ##    ## ",
        " ##    ## ",
        " ##    ## ",
        " ##    ## ",
        " ######## ",
        "  ######  ",
    },
    { /* 7 */
        " ######## ",
        " ######## ",
        "       ## ",
        "      ##  ",
        "     ###  ",
        "     ##   ",
        "    ##    ",
        "    ##    ",
        "   ##     ",
        "   ##     ",
        "   ##     ",
        "   ##     ",
    },
    { /* 8 */
        "  ######  ",
        " ######## ",
        " ##    ## ",
        " ##    ## ",
        "  ######  ",
        "  ######  ",
        " ##    ## ",
        " ##    ## ",
        " ##    ## ",
        " ##    ## ",
        " ######## ",
        "  ######  ",
    },
};

static const char *const flag_pattern[] = {
    "      #X    ",
    "    ###X    ",
    "  #####X    ",
    " ######X    ",
    "  #####X    ",
    "    ###X    ",
    "      #X    ",
    "       X    ",
    "     XXXXX  ",
    "   XXXXXXXXX",
    "   XXXXXXXXX",
};

static const char *const question_pattern[] = {
    "  XXXX  ",
    " XXXXXX ",
    " XX  XX ",
    "     XX ",
    "    XX  ",
    "   XX   ",
    "   XX   ",
    "        ",
    "   XX   ",
    "   XX   ",
};

static const char *const mine_pattern[] = {
    "      X      ",
    "      X      ",
    "  X  XXX  X  ",
    "   XXXXXXX   ",
    "  XX..XXXXX  ",
    "  XX..XXXXX  ",
    "XXXXXXXXXXXXX",
    "  XXXXXXXXX  ",
    "  XXXXXXXXX  ",
    "   XXXXXXX   ",
    "  X  XXX  X  ",
    "      X      ",
    "      X      ",
};

static bool is_cell_depressed(int cx, int cy)
{
    if (state != STATE_READY && state != STATE_PLAYING)
        return false;
    if (!in_bounds(press_x, press_y))
        return false;
    const struct cell *c = &grid[cy][cx];
    if (c->is_revealed || c->mark == MARK_FLAG)
        return false;
    if (chording) {
        int dx = cx - press_x, dy = cy - press_y;
        return dx >= -1 && dx <= 1 && dy >= -1 && dy <= 1;
    }
    if (left_down) {
        if (cx == press_x && cy == press_y)
            return true;
        /* Preview chord when holding left-click on a satisfied revealed number. */
        const struct cell *center = &grid[press_y][press_x];
        if (state == STATE_PLAYING && center->is_revealed && center->adjacent > 0 &&
            adjacent_flags(press_x, press_y) == center->adjacent) {
            int dx = cx - press_x, dy = cy - press_y;
            return dx >= -1 && dx <= 1 && dy >= -1 && dy <= 1;
        }
    }
    return false;
}

static void draw_cross(int x, int y, int size, uint32_t colour)
{
    for (int i = 0; i < size; i++) {
        fill(x + i, y + i, 2, 2, colour);
        fill(x + size - 1 - i, y + i, 2, 2, colour);
    }
}

static void draw_cell(int cx, int cy)
{
    int x = layout.board_x + cx * CELL_SIZE;
    int y = layout.board_y + cy * CELL_SIZE;
    const struct cell *c = &grid[cy][cx];

    if (c->is_revealed) {
        fill(x, y, CELL_SIZE, CELL_SIZE, c->is_hit ? COLOUR_HIT_BG : COLOUR_FACE);
        fill(x, y, CELL_SIZE, 1, COLOUR_SHADE);
        fill(x, y, 1, CELL_SIZE, COLOUR_SHADE);
        if (c->is_mine) {
            draw_pattern(x + 4, y + 4, mine_pattern, 13, COLOUR_OUTLINE);
        } else if (c->adjacent > 0 && c->adjacent <= 8) {
            draw_pattern(x + 5, y + 4, digit_patterns[c->adjacent], 12,
                         number_colours[c->adjacent]);
        }
        return;
    }

    if (state == STATE_LOST) {
        if (c->is_mine && c->mark != MARK_FLAG) {
            fill(x, y, CELL_SIZE, CELL_SIZE, COLOUR_FACE);
            fill(x, y, CELL_SIZE, 1, COLOUR_SHADE);
            fill(x, y, 1, CELL_SIZE, COLOUR_SHADE);
            draw_pattern(x + 4, y + 4, mine_pattern, 13, COLOUR_OUTLINE);
            return;
        }
        if (!c->is_mine && c->mark == MARK_FLAG) {
            fill(x, y, CELL_SIZE, CELL_SIZE, COLOUR_FACE);
            fill(x, y, CELL_SIZE, 1, COLOUR_SHADE);
            fill(x, y, 1, CELL_SIZE, COLOUR_SHADE);
            draw_pattern(x + 4, y + 4, mine_pattern, 13, COLOUR_OUTLINE);
            draw_cross(x + 4, y + 4, 12, COLOUR_FLAG);
            return;
        }
    }

    if (is_cell_depressed(cx, cy)) {
        fill(x, y, CELL_SIZE, CELL_SIZE, COLOUR_FACE);
        fill(x, y, CELL_SIZE, 1, COLOUR_SHADE);
        fill(x, y, 1, CELL_SIZE, COLOUR_SHADE);
        if (c->mark == MARK_QUESTION)
            draw_pattern(x + 6, y + 5, question_pattern, 10, COLOUR_TEXT);
        return;
    }

    fill(x, y, CELL_SIZE, CELL_SIZE, COLOUR_FACE);
    draw_raised_thick(x, y, CELL_SIZE, CELL_SIZE, 2);
    if (c->mark == MARK_FLAG)
        draw_pattern(x + 3, y + 4, flag_pattern, 11, COLOUR_FLAG);
    else if (c->mark == MARK_QUESTION)
        draw_pattern(x + 6, y + 5, question_pattern, 10, COLOUR_TEXT);
}

static void draw_menu_button(struct area area, const char *label, bool hovered)
{
    if (hovered) {
        fill(area.x, area.y, area.width, area.height, COLOUR_FACE);
        draw_raised(area.x, area.y, area.width, area.height);
    }
    int ty = area.y + (area.height - TEXT_HEIGHT) / 2;
    draw_text(&font_regular, area.x + 6, ty, label, strlen(label), COLOUR_TEXT);
}

static void draw(struct window *self, int width, int height)
{
    (void)self;
    fill(0, 0, width, height, COLOUR_FACE);

    /* Menu bar */
    draw_menu_button(layout.menu_game, "Game", hovered_menu == 0);
    draw_menu_button(layout.menu_help, "Help", hovered_menu == 1);
    fill(0, MENU_HEIGHT - 1, width, 1, COLOUR_SHADE);

    /* Outer beveled frame below menu bar */
    draw_raised_thick(0, MENU_HEIGHT, width, height - MENU_HEIGHT, 2);

    /* Header panel */
    fill(layout.header.x, layout.header.y, layout.header.width, layout.header.height, COLOUR_FACE);
    draw_sunken_thick(layout.header.x, layout.header.y, layout.header.width, layout.header.height,
                      HEADER_BEVEL);
    draw_led_display(layout.mine_counter, mine_count - flag_count);
    draw_smiley();
    draw_led_display(layout.timer, elapsed_seconds);

    /* Board frame & cells */
    draw_sunken_thick(layout.board_frame.x, layout.board_frame.y, layout.board_frame.width,
                      layout.board_frame.height, BOARD_BEVEL);
    for (int y = 0; y < rows; y++) {
        for (int x = 0; x < cols; x++)
            draw_cell(x, y);
    }
}

/* --- Menus & window lifecycle ---------------------------------------------- */

static void closed(struct window *self)
{
    (void)self;
}

static void tick(struct window *self)
{
    (void)self;
    if (state != STATE_PLAYING)
        return;
    int now = (int)((uptime() - start_time) / 1000);
    if (now > 999)
        now = 999;
    if (now != elapsed_seconds) {
        elapsed_seconds = now;
        redraw_timer();
    }
}

static void key(struct window *self, const struct key *k);
static void pointer(struct window *self, const struct pointer *p);

static const struct window_type window_type = {
    .draw = draw,
    .key = key,
    .pointer = pointer,
    .tick = tick,
    .closed = closed,
};

static void reopen_window(void)
{
    struct window *old = main_window;
    active_slot = 1 - active_slot;
    main_window = &window_slots[active_slot];
    window_open(main_window, &window_type, layout.width, layout.height, "Minesweeper", NULL);
    if (old)
        window_close(old);
}

static void set_difficulty(int diff)
{
    if (diff < 0 || diff >= DIFFICULTY_COUNT)
        return;
    bool size_changed = difficulties[diff].cols != cols || difficulties[diff].rows != rows;
    current_difficulty = diff;
    start_new_game();
    if (size_changed)
        reopen_window();
}

static void menu_new_game(struct window *self)
{
    (void)self;
    start_new_game();
}

static void menu_beginner(struct window *self)
{
    (void)self;
    set_difficulty(0);
}

static void menu_intermediate(struct window *self)
{
    (void)self;
    set_difficulty(1);
}

static void menu_expert(struct window *self)
{
    (void)self;
    set_difficulty(2);
}

static void menu_toggle_marks(struct window *self)
{
    (void)self;
    use_marks = !use_marks;
    if (!use_marks) {
        for (int y = 0; y < rows; y++) {
            for (int x = 0; x < cols; x++) {
                if (grid[y][x].mark == MARK_QUESTION)
                    grid[y][x].mark = MARK_NONE;
            }
        }
        redraw_board();
    }
}

static void menu_close(struct window *self)
{
    window_close(self);
}

static void menu_how_to_play(struct window *self)
{
    dialog_tell(self, "How to Play",
                "Left-click a square to reveal it. Right-click to place or remove a flag. "
                "The numbers tell how many mines touch that square.\n\n"
                "Middle-click, press both buttons, or click a satisfied number to reveal its "
                "unflagged neighbors. Clear every safe square to win.\n\n"
                "Keys: N or R for a new game, 1/2/3 for difficulty, M for (?) marks.");
}

static void open_game_menu(struct window *self)
{
    const struct menu_item items[] = {
        { "New Game", ICON_COUNT, menu_new_game, false, false },
        { current_difficulty == 0 ? "* Beginner (9x9)" : "  Beginner (9x9)",
          ICON_COUNT, menu_beginner, false, true },
        { current_difficulty == 1 ? "* Intermediate (16x16)" : "  Intermediate (16x16)",
          ICON_COUNT, menu_intermediate, false, false },
        { current_difficulty == 2 ? "* Expert (30x16)" : "  Expert (30x16)",
          ICON_COUNT, menu_expert, false, false },
        { use_marks ? "* Marks (?)" : "  Marks (?)",
          ICON_COUNT, menu_toggle_marks, false, true },
        { "Close", ICON_COUNT, menu_close, false, true },
    };
    window_menu(self, layout.menu_game.x, MENU_HEIGHT, items,
                (int)(sizeof(items) / sizeof(items[0])));
}

static void open_help_menu(struct window *self)
{
    const struct menu_item items[] = {
        { "How to Play", ICON_COUNT, menu_how_to_play, false, false },
    };
    window_menu(self, layout.menu_help.x, MENU_HEIGHT, items,
                (int)(sizeof(items) / sizeof(items[0])));
}

/* --- Input ----------------------------------------------------------------- */

static void key(struct window *self, const struct key *k)
{
    if (k->code == 'n' || k->code == 'N' || k->code == 'r' || k->code == 'R')
        start_new_game();
    else if (k->code == '1')
        set_difficulty(0);
    else if (k->code == '2')
        set_difficulty(1);
    else if (k->code == '3')
        set_difficulty(2);
    else if (k->code == 'm' || k->code == 'M')
        menu_toggle_marks(self);
    else if (k->code == CTRL('Q'))
        window_close(self);
}

static void update_menu_hover(int x, int y)
{
    int next = -1;
    if (area_contains(layout.menu_game, x, y))
        next = 0;
    else if (area_contains(layout.menu_help, x, y))
        next = 1;
    if (next != hovered_menu) {
        hovered_menu = next;
        window_area_changed(main_window, (struct area){ 0, 0, layout.width, MENU_HEIGHT });
    }
}

static void redraw_preview(int old_x, int old_y, bool was_chording, int new_x, int new_y)
{
    if (in_bounds(old_x, old_y)) {
        if (was_chording || (state == STATE_PLAYING && grid[old_y][old_x].is_revealed))
            mark_area_around(old_x, old_y);
        else
            window_area_changed(main_window, cell_area(old_x, old_y));
    }
    if (in_bounds(new_x, new_y)) {
        if (chording || (state == STATE_PLAYING && grid[new_y][new_x].is_revealed))
            mark_area_around(new_x, new_y);
        else
            window_area_changed(main_window, cell_area(new_x, new_y));
    }
}

static void pointer(struct window *self, const struct pointer *p)
{
    int cx = -1, cy = -1;
    bool on_board = cell_at(p->x, p->y, &cx, &cy);
    bool can_play = state == STATE_READY || state == STATE_PLAYING;

    if (p->action == POINTER_LEFT) {
        update_menu_hover(-1, -1);
        if (smiley_pressed && smiley_inside) {
            smiley_inside = false;
            redraw_smiley();
        }
        if (left_down || chording) {
            int old_x = press_x, old_y = press_y;
            press_x = -1;
            press_y = -1;
            redraw_preview(old_x, old_y, chording, -1, -1);
            redraw_smiley();
        }
        return;
    }

    if (p->action == POINTER_MOVED) {
        update_menu_hover(p->x, p->y);
        if (smiley_pressed) {
            bool inside = area_contains(layout.smiley, p->x, p->y);
            if (inside != smiley_inside) {
                smiley_inside = inside;
                redraw_smiley();
            }
            return;
        }
        if ((left_down || chording) && can_play) {
            int new_x = on_board ? cx : -1;
            int new_y = on_board ? cy : -1;
            if (new_x != press_x || new_y != press_y) {
                int old_x = press_x, old_y = press_y;
                press_x = new_x;
                press_y = new_y;
                redraw_preview(old_x, old_y, chording, new_x, new_y);
                redraw_smiley();
            }
        }
        return;
    }

    if (p->action == POINTER_PRESSED) {
        if (p->button == BUTTON_LEFT) {
            if (area_contains(layout.menu_game, p->x, p->y)) {
                update_menu_hover(-1, -1);
                open_game_menu(self);
                return;
            }
            if (area_contains(layout.menu_help, p->x, p->y)) {
                update_menu_hover(-1, -1);
                open_help_menu(self);
                return;
            }
            if (area_contains(layout.smiley, p->x, p->y)) {
                smiley_pressed = true;
                smiley_inside = true;
                redraw_smiley();
                return;
            }
            if (on_board && can_play) {
                left_down = true;
                press_x = cx;
                press_y = cy;
                if (right_down)
                    chording = true;
                redraw_preview(-1, -1, chording, cx, cy);
                redraw_smiley();
            }
        } else if (p->button == BUTTON_RIGHT) {
            right_down = true;
            if (left_down && can_play && on_board) {
                int old_x = press_x, old_y = press_y;
                chording = true;
                press_x = cx;
                press_y = cy;
                redraw_preview(old_x, old_y, false, cx, cy);
                redraw_smiley();
            } else if (on_board && can_play) {
                cycle_mark(cx, cy);
            }
        } else if (p->button == BUTTON_MIDDLE) {
            if (on_board && can_play) {
                middle_down = true;
                chording = true;
                press_x = cx;
                press_y = cy;
                redraw_preview(-1, -1, true, cx, cy);
                redraw_smiley();
            }
        }
        return;
    }

    if (p->action == POINTER_RELEASED) {
        if (smiley_pressed && p->button == BUTTON_LEFT) {
            bool inside = area_contains(layout.smiley, p->x, p->y);
            smiley_pressed = false;
            smiley_inside = false;
            if (inside)
                start_new_game();
            else
                redraw_smiley();
            return;
        }

        if (chording) {
            int tx = on_board ? cx : press_x;
            int ty = on_board ? cy : press_y;
            int old_x = press_x, old_y = press_y;
            bool was_left = left_down, was_right = right_down;
            if (p->button == BUTTON_LEFT)
                left_down = false;
            else if (p->button == BUTTON_RIGHT)
                right_down = false;
            else if (p->button == BUTTON_MIDDLE)
                middle_down = false;

            chording = false;
            press_x = -1;
            press_y = -1;
            redraw_preview(old_x, old_y, true, -1, -1);
            if (was_left && was_right && (left_down || right_down))
                skip_left_release = true;
            if (on_board && can_play)
                chord_cell(tx, ty);
            redraw_smiley();
            return;
        }

        if (p->button == BUTTON_LEFT && left_down) {
            int old_x = press_x, old_y = press_y;
            left_down = false;
            press_x = -1;
            press_y = -1;
            redraw_preview(old_x, old_y, false, -1, -1);
            if (!skip_left_release && on_board && can_play) {
                const struct cell *c = &grid[cy][cx];
                if (!c->is_revealed)
                    reveal_cell(cx, cy);
                else if (c->adjacent > 0)
                    chord_cell(cx, cy);
            }
            skip_left_release = false;
            redraw_smiley();
        } else if (p->button == BUTTON_RIGHT) {
            right_down = false;
            if (!left_down && !middle_down)
                skip_left_release = false;
        } else if (p->button == BUTTON_MIDDLE) {
            middle_down = false;
        }
    }
}

/* --- Entry point ----------------------------------------------------------- */

int main(int argc, char **argv)
{
    (void)argv;
    if (argc > 1) {
        fdprintf(STDERR, "usage: minesweeper\n");
        return 2;
    }
    gui_start("minesweeper");
    seed_rng();
    start_new_game();
    main_window = &window_slots[active_slot];
    window_open(main_window, &window_type, layout.width, layout.height, "Minesweeper", NULL);
    static const struct application nothing;
    gui_run(&nothing);
    return 0;
}
