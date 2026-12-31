#include "browser.h"

/*
 * The layout of grids. The page says how large the columns and rows are, which are both called
 * tracks here, and which cells the children take up. Everything is done in the same way for both
 * directions. Most of this follows https://www.w3.org/TR/css-grid-1/#layout-algorithm.
 */

#define MAX_TRACKS   1000  /* that the page names in one direction */
#define MAX_LINE     10000 /* the highest one that something can be at */
#define NO_LIMIT     (INT32_MAX / 4)

enum { COLUMNS, ROWS, DIRECTIONS };

/* Instead of the room that there is: the grid is as small or as large as its content wants. */
enum { ROOM_LEAST = -2, ROOM_MOST = -1 };

enum sizing { SIZING_FIXED, SIZING_AUTO, SIZING_LEAST, SIZING_MOST, SIZING_LIMITED, SIZING_SHARE };

/* A column or row. Its size is between two that can depend on the content. */
struct track {
    uint8_t min, max;       /* enum sizing */
    bool is_collapsed;      /* nothing is in it, and the page wants it to disappear then */
    int min_size, max_size; /* for SIZING_FIXED, and the latter for SIZING_LIMITED */
    fixed share;            /* of the room that is left, for SIZING_SHARE */
    int size, limit;        /* what it has, and how much it can become */
    int more;               /* what will be added to one of these */
    int position;
};

/* A line between tracks. The first one is 0. */
struct line_name {
    struct line_name *next;
    struct text text;
    int line;
};

struct axis {
    struct track *tracks; /* those that the page names */
    int named;
    int auto_first, auto_count; /* those from repeat(auto-fit, ...) */
    struct line_name *names, **names_end;
    struct track *automatic; /* for others */
    int automatic_count;
    int area_count;

    /* With all others, for which `before` are needed at the start. */
    struct track *all;
    int count, before;
};

struct named_area {
    struct named_area *next;
    struct text name;
    int start[DIRECTIONS], end[DIRECTIONS];
};

struct cell {
    struct box *box;
    int start[DIRECTIONS], span[DIRECTIONS];
    bool is_placed[DIRECTIONS];
    /* How much room it needs at least, with nothing cut off, and at best. */
    int least, small, large;
    bool is_done;
};

struct grid {
    struct box *box;
    struct axis axes[DIRECTIONS];
    struct named_area *areas;
    struct cell *cells;
    int cell_count;
};

static int smaller(int a, int b)
{
    return a < b ? a : b;
}

static int larger(int a, int b)
{
    return a > b ? a : b;
}

static struct text part_of(const struct box *box, enum grid_part part)
{
    const struct text *text = box->is_anonymous ? NULL : box->style->grid[part];
    return text ? *text : (struct text){ "", 0 };
}

/* --- What the page says about the tracks ----------------------------------------- */

struct reader {
    struct context context;
    struct axis *axis;
    int room; /* or one of the values above */
    int gap;
    int repeats;  /* of what there is as often as it fits */
    bool is_auto; /* there is such a part */
    bool is_fit;
};

/* Read one of the two sizes. */
static void read_size(const struct reader *reader, struct text text, uint8_t *sizing, int *size,
                      fixed *share)
{
    text = text_trim(text);
    *sizing = SIZING_AUTO;
    struct scanner scanner = { text.start, text.start + text.length,
                               &reader->context.page->layout };
    struct token token = css_next(&scanner);
    if (token.type == TOKEN_DIMENSION && text_is(token.text, "fr") && share) {
        *sizing = SIZING_SHARE;
        *share = larger(token.number, 0);
    } else if (text_is(text, "min-content")) {
        *sizing = SIZING_LEAST;
    } else if (text_is(text, "max-content")) {
        *sizing = SIZING_MOST;
    } else {
        struct size read = size_parse(text, &reader->context);
        if (read.kind != SIZE_LENGTH || (read.percent != 0 && reader->room < 0))
            return;
        *sizing = SIZING_FIXED;
        *size = larger(size_in(read, larger(reader->room, 0)), 0);
    }
}

/* Cut off what is before the first comma that is not in brackets. */
static struct text first_argument(struct text *rest)
{
    size_t length = 0;
    int depth = 0;
    for (; length < rest->length && (depth > 0 || rest->start[length] != ','); length++)
        depth += (rest->start[length] == '(') - (rest->start[length] == ')');
    struct text first = text_trim((struct text){ rest->start, length });
    length += length < rest->length;
    rest->start += length;
    rest->length -= length;
    return first;
}

static struct track read_track(const struct reader *reader, struct text text, bool is_function,
                               struct text name, struct text inside)
{
    struct track track = { 0 };
    if (is_function && text_is(name, "minmax")) {
        read_size(reader, first_argument(&inside), &track.min, &track.min_size, NULL);
        read_size(reader, inside, &track.max, &track.max_size, &track.share);
    } else if (is_function && text_is(name, "fit-content")) {
        read_size(reader, inside, &track.max, &track.max_size, NULL);
        track.min = SIZING_AUTO;
        track.max = track.max == SIZING_FIXED ? SIZING_LIMITED : SIZING_AUTO;
    } else {
        read_size(reader, text, &track.max, &track.max_size, &track.share);
        track.min = track.max == SIZING_SHARE ? SIZING_AUTO : track.max;
        track.min_size = track.max_size;
    }
    return track;
}

static void add_name(struct axis *axis, struct text text, int line)
{
    struct line_name *name = layout_get(sizeof(*name));
    *name = (struct line_name){ NULL, text, line };
    *axis->names_end = name;
    axis->names_end = &name->next;
}

/* Read a list of tracks. `tracks` is for MAX_TRACKS of them. */
static int read_tracks(struct reader *reader, struct text text, struct track *tracks, int count,
                       bool is_inside)
{
    struct scanner scanner = { text.start, text.start + text.length,
                               &reader->context.page->layout };
    for (;;) {
        struct token token = css_next(&scanner);
        if (token.type == TOKEN_END)
            return count;
        if (token.type == TOKEN_SPACE)
            continue;
        struct text inside = { "", 0 };
        bool is_function = token.type == TOKEN_FUNCTION;
        bool is_name = token.type == TOKEN_OTHER && token.c == '[';
        if (is_function || is_name)
            inside = css_skip_block(&scanner);
        if (is_name) {
            struct text name;
            while ((name = text_next(&inside, ' ')).length > 0)
                add_name(reader->axis, name, count);
            continue;
        }
        if (is_function && text_is(token.text, "repeat")) {
            struct text times = first_argument(&inside);
            int number = times.length > 0 && is_digit(times.start[0]) ? parse_int(times.start, 1)
                                                                      : 0;
            if (is_inside)
                continue;
            if (number == 0) {
                reader->is_auto = true;
                reader->is_fit = text_is(times, "auto-fit");
                reader->axis->auto_first = count;
                number = reader->repeats;
            }
            int before = count;
            for (int i = 0; i < number && count < MAX_TRACKS; i++) {
                int start = count;
                count = read_tracks(reader, inside, tracks, count, true);
                if (count == start)
                    break;
            }
            if (reader->axis->auto_first == before && reader->is_auto)
                reader->axis->auto_count = count - before;
            continue;
        }
        if (count == MAX_TRACKS)
            return count;
        struct text own = { token.start, (size_t)(scanner.at - token.start) };
        tracks[count++] = read_track(reader, own, is_function, token.text, inside);
    }
}

/* Find out how often a part is to be repeated until the room is full. */
static int count_repeats(const struct reader *reader, const struct track *tracks, int count)
{
    const struct axis *axis = reader->axis;
    int64_t others = 0, part = 0;
    for (int i = 0; i < count; i++) {
        const struct track *track = &tracks[i];
        int size = track->max == SIZING_FIXED ? larger(track->max_size, track->min_size)
                                              : track->min == SIZING_FIXED ? track->min_size : 0;
        bool is_in_part = i >= axis->auto_first && i < axis->auto_first + axis->auto_count;
        *(is_in_part ? &part : &others) += larger(size, is_in_part) + reader->gap;
    }
    if (reader->room < 0 || part <= 0)
        return 1;
    int64_t repeats = (reader->room + reader->gap - others) / part;
    return repeats < 1 ? 1 : repeats > MAX_TRACKS ? MAX_TRACKS : (int)repeats;
}

static void read_axis(struct grid *grid, int direction, int room, int gap)
{
    static struct scratch scratch;
    struct axis *axis = &grid->axes[direction];
    struct reader reader = { .context = layout_context(grid->box->style), .axis = axis,
                             .room = room, .gap = gap, .repeats = 1 };
    scratch_need(&scratch, MAX_TRACKS * sizeof(struct track));
    struct track *tracks = scratch.data;
    struct text text = part_of(grid->box, direction == COLUMNS ? GRID_COLUMNS : GRID_ROWS);
    axis->names = NULL;
    axis->names_end = &axis->names;
    axis->auto_first = -1;
    int count = read_tracks(&reader, text, tracks, 0, false);
    if (reader.is_auto) {
        reader.repeats = count_repeats(&reader, tracks, count);
        axis->names = NULL;
        axis->names_end = &axis->names;
        count = read_tracks(&reader, text, tracks, 0, false);
        if (!reader.is_fit)
            axis->auto_count = 0;
    }
    axis->named = count;
    axis->tracks = layout_get((size_t)count * sizeof(*tracks));
    memcpy(axis->tracks, tracks, (size_t)count * sizeof(*tracks));

    struct axis unused = { .auto_first = -1 };
    unused.names_end = &unused.names;
    reader.axis = &unused;
    text = part_of(grid->box, direction == COLUMNS ? GRID_AUTO_COLUMNS : GRID_AUTO_ROWS);
    count = read_tracks(&reader, text, tracks, 0, true);
    if (count == 0)
        tracks[count++] = (struct track){ .min = SIZING_AUTO, .max = SIZING_AUTO };
    axis->automatic_count = count;
    axis->automatic = layout_get((size_t)count * sizeof(*tracks));
    memcpy(axis->automatic, tracks, (size_t)count * sizeof(*tracks));
}

/* Read the names of the cells: one string for each row, with one word for each column. */
static void read_areas(struct grid *grid)
{
    struct text text = part_of(grid->box, GRID_AREAS);
    struct context context = layout_context(grid->box->style);
    struct scanner scanner = { text.start, text.start + text.length, &context.page->layout };
    for (int row = 0; row < MAX_TRACKS;) {
        struct token token = css_next(&scanner);
        if (token.type == TOKEN_END)
            return;
        if (token.type != TOKEN_STRING)
            continue;
        struct text rest = token.text, name;
        int column = 0;
        for (; column < MAX_TRACKS && (name = text_next(&rest, ' ')).length > 0; column++) {
            struct named_area *area = grid->areas;
            if (name.start[0] == '.')
                continue;
            while (area && (area->name.length != name.length ||
                            memcmp(area->name.start, name.start, name.length) != 0))
                area = area->next;
            if (!area) {
                area = layout_get(sizeof(*area));
                *area = (struct named_area){ grid->areas, name, { column, row }, { 0 } };
                grid->areas = area;
            }
            area->start[COLUMNS] = smaller(area->start[COLUMNS], column);
            area->end[COLUMNS] = larger(area->end[COLUMNS], column + 1);
            area->end[ROWS] = row + 1;
        }
        grid->axes[COLUMNS].area_count = larger(grid->axes[COLUMNS].area_count, column);
        grid->axes[ROWS].area_count = ++row;
    }
}

/* --- Which cells are where ----------------------------------------------------------- */

struct place {
    enum { PLACE_AUTO, PLACE_LINE, PLACE_SPAN } type;
    int number;
};

/* How many tracks there are without those that children need besides. */
static int own_count(const struct axis *axis)
{
    return larger(axis->named, axis->area_count);
}

static bool ends_in(struct text name, const char *end)
{
    size_t length = strlen(end);
    return name.length > length &&
           text_is((struct text){ name.start + name.length - length, length }, end);
}

/* Find the line with a name, which can be the start or the end of an area. */
static int find_line(const struct grid *grid, int direction, struct text name, int which,
                     bool is_end)
{
    const struct axis *axis = &grid->axes[direction];
    struct text area_name = name;
    if (ends_in(name, "-start") || ends_in(name, "-end")) {
        is_end = ends_in(name, "-end");
        area_name.length -= is_end ? 4 : 6;
    }
    for (const struct named_area *area = grid->areas; area && which == 1; area = area->next) {
        if (area->name.length == area_name.length &&
            memcmp(area->name.start, area_name.start, area_name.length) == 0)
            return is_end ? area->end[direction] : area->start[direction];
    }
    int count = 0;
    for (int pass = 0; pass < 2; pass++) { /* first the one that is also for this end */
        const char *more = pass > 0 ? "" : is_end ? "-end" : "-start";
        size_t length = strlen(more);
        for (const struct line_name *line = axis->names; line; line = line->next) {
            if (line->text.length == name.length + length &&
                memcmp(line->text.start, name.start, name.length) == 0 &&
                memcmp(line->text.start + name.length, more, length) == 0 && ++count == which)
                return line->line;
        }
    }
    return own_count(axis) + 1;
}

/* Read something such as "3", "span 2", "main" or "main 2". */
static struct place read_line(const struct grid *grid, int direction, struct text text,
                                     bool is_end)
{
    struct place place = { PLACE_AUTO, 0 };
    struct text word, name = { 0 };
    int number = 0;
    bool is_span = false;
    while ((word = text_next(&text, ' ')).length > 0) {
        char first = word.start[0];
        if (text_is(word, "span"))
            is_span = true;
        else if (is_digit(first) || first == '-' || first == '+')
            number = parse_int(word.start + (first == '+'), 0);
        else if (!text_is(word, "auto"))
            name = word;
    }
    if (is_span) {
        place.type = PLACE_SPAN;
        place.number = number < 1 ? 1 : smaller(number, MAX_TRACKS);
    } else if (name.length > 0) {
        place.type = PLACE_LINE;
        place.number = find_line(grid, direction, name, larger(number, 1), is_end);
    } else if (number != 0) {
        place.type = PLACE_LINE;
        place.number = number > 0 ? number - 1
                                     : own_count(&grid->axes[direction]) + 1 + number;
    }
    place.number = larger(smaller(place.number, MAX_LINE), -MAX_TRACKS);
    return place;
}

/* Find out what the page says about the place of a child in one direction. */
static void read_place(const struct grid *grid, struct cell *cell, int direction)
{
    enum grid_part part = direction == COLUMNS ? GRID_COLUMN_START : GRID_ROW_START;
    struct place start = read_line(grid, direction, part_of(cell->box, part), false);
    struct place end = read_line(grid, direction,
                                        part_of(cell->box, (enum grid_part)(part + 1)), true);
    cell->is_placed[direction] = start.type == PLACE_LINE || end.type == PLACE_LINE;
    cell->span[direction] = start.type == PLACE_SPAN ? start.number
                          : end.type == PLACE_SPAN ? end.number : 1;
    if (start.type == PLACE_LINE && end.type == PLACE_LINE) {
        int from = smaller(start.number, end.number), to = larger(start.number, end.number);
        cell->start[direction] = from;
        cell->span[direction] = larger(to - from, 1);
    } else if (start.type == PLACE_LINE) {
        cell->start[direction] = start.number;
    } else if (end.type == PLACE_LINE) {
        cell->start[direction] = end.number - cell->span[direction];
    }
}

/* Which cells are taken, with one bit for each. The lines of them go in the direction in which the
 * grid is filled, and there are more of them when they are needed. */
static struct scratch taken;
static int taken_words, taken_lines;

static void need_lines(int count)
{
    if (count <= taken_lines)
        return;
    size_t line = (size_t)taken_words * sizeof(uint64_t);
    scratch_need(&taken, (size_t)count * line);
    memset((char *)taken.data + (size_t)taken_lines * line, 0,
           (size_t)(count - taken_lines) * line);
    taken_lines = count;
}

static uint64_t *taken_word(int line, int at)
{
    return (uint64_t *)taken.data + (size_t)line * (size_t)taken_words + at / 64;
}

static bool is_free(int line, int at, int lines, int length)
{
    for (int i = line; i < line + lines && i < taken_lines; i++) {
        for (int j = at; j < at + length; j++) {
            if (*taken_word(i, j) >> (j % 64) & 1)
                return false;
        }
    }
    return true;
}

static void take(int line, int at, int lines, int length)
{
    need_lines(line + lines);
    for (int i = line; i < line + lines; i++) {
        for (int j = at; j < at + length; j++)
            *taken_word(i, j) |= 1ul << (j % 64);
    }
}

/* Find a place for all children for which the page does not say it. */
static void place_cells(struct grid *grid)
{
    struct text flow = part_of(grid->box, GRID_AUTO_FLOW);
    int across = text_contains(flow, "column") ? ROWS : COLUMNS, along = !across;
    bool is_dense = text_contains(flow, "dense") && grid->cell_count <= MAX_TRACKS;
    for (int direction = 0; direction < DIRECTIONS; direction++) {
        struct axis *axis = &grid->axes[direction];
        int first = 0, last = own_count(axis);
        for (int i = 0; i < grid->cell_count; i++) {
            const struct cell *cell = &grid->cells[i];
            if (cell->is_placed[direction]) {
                first = smaller(first, cell->start[direction]);
                last = larger(last, cell->start[direction] + cell->span[direction]);
            } else {
                last = larger(last, cell->span[direction] + first);
            }
        }
        axis->before = -first;
        axis->count = last - first;
        for (int i = 0; i < grid->cell_count; i++)
            grid->cells[i].start[direction] += grid->cells[i].is_placed[direction] ? -first : 0;
    }
    int width = larger(grid->axes[across].count, 1);
    for (int i = 0; i < grid->cell_count; i++)
        width = larger(width, grid->cells[i].span[across]);
    grid->axes[across].count = width;
    taken_words = (width + 63) / 64;
    taken_lines = 0;

    /* First those with a place, then those with only a line, and then the others in order. */
    for (int i = 0; i < grid->cell_count; i++) {
        const struct cell *cell = &grid->cells[i];
        if (cell->is_placed[0] && cell->is_placed[1])
            take(cell->start[along], cell->start[across], cell->span[along], cell->span[across]);
    }
    int line = 0, at = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < grid->cell_count; i++) {
            struct cell *cell = &grid->cells[i];
            int lines = cell->span[along], length = cell->span[across];
            if ((cell->is_placed[0] && cell->is_placed[1]) || cell->is_placed[along] != (pass == 0))
                continue;
            if (cell->is_placed[along]) {
                int column = 0;
                while (column + length < width && !is_free(cell->start[along], column, lines,
                                                           length))
                    column++;
                cell->start[across] = column;
            } else {
                if (is_dense)
                    line = at = 0;
                if (cell->is_placed[across]) {
                    line += cell->start[across] < at;
                    at = cell->start[across];
                }
                while (at + length > width || !is_free(line, at, lines, length)) {
                    if (cell->is_placed[across] || at + length >= width) {
                        line++;
                        at = cell->is_placed[across] ? at : 0;
                    } else {
                        at++;
                    }
                }
                cell->start[along] = line;
                cell->start[across] = at;
            }
            take(cell->start[along], cell->start[across], lines, length);
        }
    }
    for (int i = 0; i < grid->cell_count; i++) {
        const struct cell *cell = &grid->cells[i];
        grid->axes[along].count = larger(grid->axes[along].count,
                                         cell->start[along] + cell->span[along]);
    }
}

/* Put all tracks together, those that the page names and the others. */
static void make_tracks(struct grid *grid, int direction)
{
    struct axis *axis = &grid->axes[direction];
    axis->all = layout_get((size_t)axis->count * sizeof(*axis->all));
    for (int i = 0; i < axis->count; i++) {
        int number = i - axis->before, automatic = axis->automatic_count;
        if (number >= 0 && number < axis->named)
            axis->all[i] = axis->tracks[number];
        else if (number < 0)
            axis->all[i] = axis->automatic[(number % automatic + automatic) % automatic];
        else
            axis->all[i] = axis->automatic[(number - axis->named) % automatic];
        axis->all[i].is_collapsed = axis->auto_count > 0 && number >= axis->auto_first &&
                                    number < axis->auto_first + axis->auto_count;
    }
    for (int i = 0; i < grid->cell_count && axis->auto_count > 0; i++) {
        const struct cell *cell = &grid->cells[i];
        for (int j = 0; j < cell->span[direction]; j++)
            axis->all[cell->start[direction] + j].is_collapsed = false;
    }
    for (int i = 0; i < axis->count; i++) {
        if (axis->all[i].is_collapsed)
            axis->all[i] = (struct track){ .is_collapsed = true };
    }
}

/* Read everything about a grid. */
static void prepare(struct grid *grid, struct box *box, const int rooms[DIRECTIONS],
                    const int gaps[DIRECTIONS])
{
    *grid = (struct grid){ .box = box };
    read_areas(grid);
    read_axis(grid, COLUMNS, rooms[COLUMNS], gaps[COLUMNS]);
    read_axis(grid, ROWS, rooms[ROWS], gaps[ROWS]);
    struct box **children = box_sorted_children(box, &grid->cell_count);
    grid->cells = layout_get((size_t)grid->cell_count * sizeof(*grid->cells));
    for (int i = 0; i < grid->cell_count; i++) {
        grid->cells[i].box = children[i];
        read_place(grid, &grid->cells[i], COLUMNS);
        read_place(grid, &grid->cells[i], ROWS);
    }
    place_cells(grid);
    make_tracks(grid, COLUMNS);
    make_tracks(grid, ROWS);
}

/* --- How large the tracks are ---------------------------------------------------------- */

static int gap_sum(const struct axis *axis, int gap)
{
    int count = 0;
    for (int i = 0; i < axis->count; i++)
        count += !axis->all[i].is_collapsed;
    return count > 1 ? (count - 1) * gap : 0;
}

static int limit_of(const struct track *track)
{
    return track->limit == NO_LIMIT ? track->size : track->limit;
}

/* The steps in which the tracks grow because of what is in them. */
enum step {
    STEP_LEAST, /* the size, for what they need in any case */
    STEP_SMALL, /* the size, so that nothing is cut off */
    STEP_LARGE, /* the size, so that nothing has to be split */
    STEP_SMALL_LIMIT,
    STEP_LARGE_LIMIT,
    STEPS,
};

static bool is_affected(const struct track *track, enum step step, bool only_shares)
{
    if (track->is_collapsed || (only_shares && track->max != SIZING_SHARE))
        return false;
    switch (step) {
    case STEP_LEAST:
        return track->min != SIZING_FIXED;
    case STEP_SMALL:
        return track->min == SIZING_LEAST || track->min == SIZING_MOST;
    case STEP_LARGE:
        return track->min == SIZING_MOST;
    case STEP_SMALL_LIMIT:
        return track->max != SIZING_FIXED && track->max != SIZING_SHARE;
    default:
        return track->max == SIZING_AUTO || track->max == SIZING_MOST ||
               track->max == SIZING_LIMITED;
    }
}

/* Find out how much the tracks of a cell have to grow, so that it fits. */
static void share_need(struct track *tracks, int count, enum step step, int need, int gap,
                       bool only_shares)
{
    bool is_limit = step >= STEP_SMALL_LIMIT;
    int affected = 0;
    int64_t shares = 0;
    for (int i = 0; i < count; i++) {
        need -= is_limit ? limit_of(&tracks[i]) : tracks[i].size;
        need -= i > 0 && !tracks[i].is_collapsed ? gap : 0;
        if (is_affected(&tracks[i], step, only_shares)) {
            affected++;
            shares += tracks[i].share;
        }
    }
    if (need <= 0 || affected == 0)
        return;
    static struct scratch scratch;
    scratch_need(&scratch, (size_t)count * sizeof(int));
    int *added = scratch.data;
    memset(added, 0, (size_t)count * sizeof(int));
    if (only_shares && shares > 0) {
        for (int i = 0; i < count; i++) {
            if (!is_affected(&tracks[i], step, true) || tracks[i].share == 0)
                continue;
            int part = (int)((int64_t)need * tracks[i].share / shares);
            added[i] = part;
            need -= part;
            shares -= tracks[i].share;
        }
        affected = 0;
    }
    /* First each only gets as much as its limit allows, and then as much as is needed. */
    for (int pass = is_limit ? 1 : 0; pass < 2 && need > 0 && affected > 0; pass++) {
        for (bool has_grown = true; has_grown && need > 0;) {
            int growing = 0;
            for (int i = 0; i < count; i++)
                growing += is_affected(&tracks[i], step, only_shares) &&
                           (pass > 0 || tracks[i].size + added[i] < tracks[i].limit);
            has_grown = false;
            for (int i = 0; i < count && growing > 0; i++) {
                int room = pass > 0 ? need : tracks[i].limit - tracks[i].size - added[i];
                if (!is_affected(&tracks[i], step, only_shares) || room <= 0)
                    continue;
                int part = smaller((need + growing - 1) / growing, room);
                added[i] += part;
                need -= part;
                growing--;
                has_grown |= part > 0;
            }
        }
    }
    for (int i = 0; i < count; i++)
        tracks[i].more = larger(tracks[i].more, added[i]);
}

static void grow(struct track *track, enum step step)
{
    if (step >= STEP_SMALL_LIMIT) {
        if (track->more > 0 || track->limit == NO_LIMIT)
            track->limit = limit_of(track) + track->more;
        if (track->max == SIZING_LIMITED)
            track->limit = smaller(track->limit, larger(track->max_size, track->size));
    } else {
        track->size += track->more;
        track->limit = larger(track->limit, track->size);
    }
    track->more = 0;
}

static bool has_share(const struct track *tracks, int count)
{
    for (int i = 0; i < count; i++) {
        if (tracks[i].max == SIZING_SHARE)
            return true;
    }
    return false;
}

/* Let the tracks grow for all cells that go over so many of them. */
static void grow_for(struct grid *grid, int direction, int span, int room, int gap,
                     bool only_shares)
{
    struct axis *axis = &grid->axes[direction];
    for (enum step step = STEP_LEAST; step < STEPS; step++) {
        if (only_shares && step >= STEP_SMALL_LIMIT)
            break;
        int first = axis->count, last = 0;
        for (int i = 0; i < grid->cell_count; i++) {
            struct cell *cell = &grid->cells[i];
            struct track *tracks = axis->all + cell->start[direction];
            if (cell->is_done || (!only_shares && cell->span[direction] != span) ||
                has_share(tracks, cell->span[direction]) != only_shares)
                continue;
            int need = step == STEP_LEAST ? (room == ROOM_LEAST ? cell->small
                                             : room == ROOM_MOST ? cell->large : cell->least)
                     : step == STEP_LARGE || step == STEP_LARGE_LIMIT ? cell->large : cell->small;
            share_need(tracks, cell->span[direction], step, need, gap, only_shares);
            first = smaller(first, cell->start[direction]);
            last = larger(last, cell->start[direction] + cell->span[direction]);
        }
        for (int i = first; i < last; i++) {
            struct track *track = &axis->all[i];
            /* The limits of those without a cell of this kind stay open. */
            if (track->more > 0 || (step >= STEP_SMALL_LIMIT && track->limit != NO_LIMIT))
                grow(track, step);
        }
    }
}

#define SHARE_ONE (FIXED_ONE * FIXED_ONE) /* sizes have so many parts here */

/* The size of one share, with which the tracks fill the room. It is rounded up. */
static int64_t find_share(const struct track *tracks, int count, int room, int gaps)
{
    static struct scratch scratch;
    scratch_need(&scratch, (size_t)count);
    bool *is_fixed = scratch.data;
    memset(is_fixed, 0, (size_t)count);
    for (;;) {
        int64_t left = (int64_t)room - gaps, shares = 0;
        for (int i = 0; i < count; i++) {
            if (tracks[i].max == SIZING_SHARE && !is_fixed[i])
                shares += tracks[i].share;
            else
                left -= tracks[i].size;
        }
        if (shares == 0 || left <= 0)
            return 0;
        shares = shares < FIXED_ONE ? FIXED_ONE : shares;
        int64_t share = (left * SHARE_ONE + shares - 1) / shares;
        bool is_new = false;
        for (int i = 0; i < count; i++) { /* those that already are larger do not take part */
            if (tracks[i].max == SIZING_SHARE && !is_fixed[i] &&
                tracks[i].size > (share * tracks[i].share + SHARE_ONE - 1) / SHARE_ONE)
                is_fixed[i] = is_new = true;
        }
        if (!is_new)
            return share;
    }
}

/* Give the tracks with shares what they get of the room, without losing pixels. */
static void apply_shares(struct grid *grid, int direction, int room, int gap)
{
    struct axis *axis = &grid->axes[direction];
    int gaps = gap_sum(axis, gap);
    int64_t share = 0;
    if (room >= 0) {
        share = find_share(axis->all, axis->count, room, gaps);
    } else if (room == ROOM_MOST) {
        for (int i = 0; i < axis->count; i++) {
            const struct track *track = &axis->all[i];
            int64_t own = track->size * (int64_t)SHARE_ONE / larger(track->share, FIXED_ONE);
            if (track->max == SIZING_SHARE && own > share)
                share = own;
        }
        for (int i = 0; i < grid->cell_count; i++) {
            const struct cell *cell = &grid->cells[i];
            const struct track *tracks = axis->all + cell->start[direction];
            int span = cell->span[direction];
            int64_t own = has_share(tracks, span)
                              ? find_share(tracks, span, cell->large, (span - 1) * gap) : 0;
            share = own > share ? own : share;
        }
    }
    int64_t rest = 0;
    for (int i = 0; i < axis->count; i++) {
        struct track *track = &axis->all[i];
        if (track->max != SIZING_SHARE)
            continue;
        int64_t size = share * track->share;
        if (size / SHARE_ONE < track->size)
            continue;
        rest += size % SHARE_ONE;
        size = size / SHARE_ONE + rest / SHARE_ONE;
        rest %= SHARE_ONE;
        track->size = size > NO_LIMIT ? NO_LIMIT : (int)size;
    }
}

/* Divide room among tracks, up to their limits or without. */
static void divide(struct axis *axis, int free, bool only_auto)
{
    for (bool has_grown = true; has_grown && free > 0;) {
        int growing = 0;
        for (int i = 0; i < axis->count; i++) {
            const struct track *track = &axis->all[i];
            growing += only_auto ? track->max == SIZING_AUTO && !track->is_collapsed
                                 : track->size < track->limit;
        }
        has_grown = false;
        for (int i = 0; i < axis->count && growing > 0; i++) {
            struct track *track = &axis->all[i];
            int room = only_auto ? free : track->limit - track->size;
            if (room <= 0 || (only_auto && (track->max != SIZING_AUTO || track->is_collapsed)))
                continue;
            int part = smaller(free / growing, room);
            track->size += part;
            free -= part;
            growing--;
            has_grown |= part > 0;
        }
        if (only_auto)
            break;
    }
}

static int size_sum(const struct axis *axis)
{
    int64_t sum = 0;
    for (int i = 0; i < axis->count; i++)
        sum += axis->all[i].size;
    return sum > NO_LIMIT ? NO_LIMIT : (int)sum;
}

/* Find out the sizes of all tracks in one direction, for what the cells need. */
static void size_tracks(struct grid *grid, int direction, int room, int gap, enum arrange arrange)
{
    struct axis *axis = &grid->axes[direction];
    bool has_shares = has_share(axis->all, axis->count);
    for (int i = 0; i < axis->count; i++) {
        struct track *track = &axis->all[i];
        track->size = track->min == SIZING_FIXED ? track->min_size : 0;
        track->limit = track->max == SIZING_FIXED ? track->max_size : NO_LIMIT;
        track->limit = larger(track->limit, track->size);
    }
    int next = 1;
    for (int i = 0; i < grid->cell_count; i++)
        grid->cells[i].is_done = false;
    while (next < INT32_MAX) {
        int span = next;
        grow_for(grid, direction, span, room, gap, false);
        next = INT32_MAX;
        for (int i = 0; i < grid->cell_count; i++) {
            if (grid->cells[i].span[direction] > span)
                next = smaller(next, grid->cells[i].span[direction]);
        }
    }
    if (has_shares)
        grow_for(grid, direction, 0, room, gap, true);
    for (int i = 0; i < axis->count; i++) {
        struct track *track = &axis->all[i];
        if (track->limit == NO_LIMIT || track->max == SIZING_SHARE)
            track->limit = track->size;
    }
    int gaps = gap_sum(axis, gap);
    if (room >= 0)
        divide(axis, room - gaps - size_sum(axis), false);
    for (int i = 0; i < axis->count && room == ROOM_MOST; i++)
        axis->all[i].size = axis->all[i].limit;
    if (has_shares)
        apply_shares(grid, direction, room, gap);
    if (room >= 0 && (arrange == ARRANGE_NORMAL || arrange == ARRANGE_STRETCH))
        divide(axis, room - gaps - size_sum(axis), true);
}

/* --- Putting it together ----------------------------------------------------------------- */

static int margins_of(const struct box *box, int direction)
{
    return direction == COLUMNS ? box->margin[SIDE_LEFT] + box->margin[SIDE_RIGHT]
                                : box->margin[SIDE_TOP] + box->margin[SIDE_BOTTOM];
}

/* How wide the children want to be. */
static void measure_cells(struct grid *grid)
{
    const struct axis *axis = &grid->axes[COLUMNS];
    for (int i = 0; i < grid->cell_count; i++) {
        struct cell *cell = &grid->cells[i];
        struct box *box = cell->box;
        const struct style *style = box->style;
        box_measure(box);
        box_edges(box, 0);
        int margins = margins_of(box, COLUMNS), wanted = box_wanted_width(box, 0);
        cell->small = box->min_content + margins;
        cell->large = box->max_content + margins;
        bool has_auto = false, only_fixed = true;
        int64_t limit = 0;
        const struct track *tracks = axis->all + cell->start[COLUMNS];
        for (int j = 0; j < cell->span[COLUMNS]; j++) {
            has_auto |= tracks[j].min == SIZING_AUTO;
            only_fixed &= tracks[j].max == SIZING_FIXED;
            limit += tracks[j].max_size;
        }
        bool crosses_share = cell->span[COLUMNS] > 1 && has_share(tracks, cell->span[COLUMNS]);
        if (wanted >= 0 && style->width.percent == 0) {
            cell->least = box_limit_width(box, 0, wanted) + margins;
        } else if (has_auto && !crosses_share &&
                   (box->is_anonymous || (style->min_width.kind == SIZE_AUTO &&
                                          style->overflow == OVERFLOW_VISIBLE))) {
            cell->least = only_fixed && limit < cell->small ? (int)limit : cell->small;
        } else {
            cell->least = box_limit_width(box, 0, 0) + margins;
        }
    }
}

void grid_measure(struct box *box)
{
    int gap = size_in(box->style->column_gap, 0);
    struct grid grid;
    for (int room = ROOM_LEAST; room <= ROOM_MOST; room++) {
        prepare(&grid, box, (const int[]){ room, ROOM_MOST }, (const int[]){ gap, 0 });
        measure_cells(&grid);
        size_tracks(&grid, COLUMNS, room, gap, ARRANGE_START);
        *(room == ROOM_LEAST ? &box->min_content : &box->max_content) =
            size_sum(&grid.axes[COLUMNS]) + gap_sum(&grid.axes[COLUMNS], gap);
    }
}

/* Find out where the tracks are. */
static void set_positions(struct axis *axis, int start, int room, int gap, enum arrange arrange)
{
    int between = 0, first = 0, count = 0;
    for (int i = 0; i < axis->count; i++)
        count += !axis->all[i].is_collapsed;
    if (room >= 0 && count > 0)
        arrange_room(arrange, false, room - size_sum(axis) - gap_sum(axis, gap), count, &first,
                     &between);
    start += first;
    for (int i = 0; i < axis->count; i++) {
        axis->all[i].position = start;
        start += axis->all[i].size + (axis->all[i].is_collapsed ? 0 : gap + between);
    }
}

/* The size of the area that a cell has in one direction. */
static int area_size(const struct grid *grid, const struct cell *cell, int direction)
{
    const struct track *first = &grid->axes[direction].all[cell->start[direction]];
    const struct track *last = first + cell->span[direction] - 1;
    return larger(last->position + last->size - first->position, 0);
}

static bool has_auto_margin(const struct box *box, int first, int second)
{
    return !box->is_anonymous && (box->style->margin[first].kind == SIZE_AUTO ||
                                  box->style->margin[second].kind == SIZE_AUTO);
}

/* How a child is put into its area. Pictures and the like are not stretched by default. */
static enum arrange alignment(const struct box *box, const struct box *child, int direction)
{
    const struct style *own = child->style, *outer = box->style;
    enum arrange arrange = ARRANGE_AUTO;
    if (!child->is_anonymous)
        arrange = (enum arrange)(direction == COLUMNS ? own->justify_self : own->align_self);
    if (arrange == ARRANGE_AUTO)
        arrange = (enum arrange)(direction == COLUMNS ? outer->justify_items : outer->align_items);
    if (arrange != ARRANGE_AUTO && arrange != ARRANGE_NORMAL)
        return arrange;
    bool has_height = direction == ROWS && !child->is_anonymous && own->aspect != 0;
    return child->type == BOX_PICTURE || child->type == BOX_CONTROL || has_height
               ? ARRANGE_START
               : ARRANGE_STRETCH;
}

/* The distance from the start of the area, without the margin there. */
static int offset_in(const struct box *box, const struct box *child, int direction, int room)
{
    int first = direction == COLUMNS ? SIDE_LEFT : SIDE_TOP;
    int second = direction == COLUMNS ? SIDE_RIGHT : SIDE_BOTTOM;
    if (has_auto_margin(child, first, second)) {
        bool at_start = child->style->margin[first].kind == SIZE_AUTO;
        bool at_end = child->style->margin[second].kind == SIZE_AUTO;
        return room <= 0 || !at_start ? 0 : at_end ? room / 2 : room;
    }
    return align_offset(alignment(box, child, direction), room);
}

/* The layout of the children in their columns, which gives their heights. */
static void layout_cells(struct grid *grid)
{
    for (int i = 0; i < grid->cell_count; i++) {
        struct cell *cell = &grid->cells[i];
        struct box *child = cell->box;
        int width = area_size(grid, cell, COLUMNS);
        box_edges(child, width);
        bool fills = alignment(grid->box, child, COLUMNS) == ARRANGE_STRETCH &&
                     !has_auto_margin(child, SIDE_LEFT, SIDE_RIGHT);
        int margins = margins_of(child, COLUMNS);
        box_layout_alone(child, box_choose_width(child, width, width - margins, !fills), -1);
        cell->least = cell->small = cell->large = child->height + margins_of(child, ROWS);
    }
}

/* Now that the rows are known too, put the children into their areas. */
static void place_children(struct grid *grid)
{
    struct box *box = grid->box;
    for (int i = 0; i < grid->cell_count; i++) {
        const struct cell *cell = &grid->cells[i];
        struct box *child = cell->box;
        int width = area_size(grid, cell, COLUMNS), height = area_size(grid, cell, ROWS);
        int vertical = margins_of(child, ROWS);
        box->inner_height = height; /* a percentage is one of the area */
        int wanted = box_wanted_height(child);
        if (wanted >= 0)
            box_stretch(child, child->width, box_limit_height(child, wanted));
        else if (alignment(box, child, ROWS) == ARRANGE_STRETCH &&
                 !has_auto_margin(child, SIDE_TOP, SIDE_BOTTOM))
            box_stretch(child, child->width, box_limit_height(child, height - vertical));
        child->x = grid->axes[COLUMNS].all[cell->start[COLUMNS]].position +
                   child->margin[SIDE_LEFT] +
                   offset_in(box, child, COLUMNS, width - child->width -
                                                      margins_of(child, COLUMNS));
        child->y = grid->axes[ROWS].all[cell->start[ROWS]].position + child->margin[SIDE_TOP] +
                   offset_in(box, child, ROWS, height - child->height - vertical);
        if (child->first_baseline >= 0 && cell->start[ROWS] == 0 && box->first_baseline < 0)
            box->first_baseline = box->baseline = child->y + child->first_baseline;
    }
}

int grid_layout(struct box *box, int width, int height)
{
    const struct style *style = box->style;
    int x = box->border[SIDE_LEFT] + box->padding[SIDE_LEFT];
    int y = box->border[SIDE_TOP] + box->padding[SIDE_TOP];
    int extra = box_extra_height(box), known = box->inner_height;
    int gaps[] = { size_in(style->column_gap, width), size_in(style->row_gap, larger(height, 0)) };
    enum arrange columns = (enum arrange)style->justify, rows = (enum arrange)style->align_content;
    struct grid grid;
    prepare(&grid, box, (const int[]){ width, height < 0 ? ROOM_MOST : height }, gaps);
    measure_cells(&grid);
    size_tracks(&grid, COLUMNS, width, gaps[COLUMNS], columns);
    set_positions(&grid.axes[COLUMNS], x, width, gaps[COLUMNS], columns);
    layout_cells(&grid);

    size_tracks(&grid, ROWS, height < 0 ? ROOM_MOST : height, gaps[ROWS], rows);
    int content = size_sum(&grid.axes[ROWS]) + gap_sum(&grid.axes[ROWS], gaps[ROWS]);
    if (height < 0) { /* there can be more room than the rows need, or less */
        int limited = box_limit_height(box, content + extra) - extra;
        if (limited > content)
            size_tracks(&grid, ROWS, limited, gaps[ROWS], rows);
        height = content = larger(limited, content);
    }
    set_positions(&grid.axes[ROWS], y, height, gaps[ROWS], rows);
    place_children(&grid);
    box->inner_height = known;
    return content;
}
