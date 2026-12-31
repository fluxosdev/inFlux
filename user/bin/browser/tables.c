#include "browser.h"

/* The layout of tables: how wide the columns are, how high the rows, and which cells are where. */

#define MAX_COLUMNS 1000

struct cell {
    struct box *box;
    int row, column, row_span, column_span;
};

struct column {
    int least, wide; /* from the content */
    int fixed;       /* from the page, or -1 */
    int percent;     /* the same, in 1/64 */
    int width, x;
};

struct table {
    struct cell *cells;
    int cell_count;
    struct box **rows;
    int row_count, column_count;
    struct column *columns;
    int gap_x, gap_y;   /* between the cells... */
    int edge_x, edge_y; /* ...and around all of them */
    int top, bottom;    /* of the part without the captions, relative to the box */
};

static int least(int a, int b)
{
    return a < b ? a : b;
}

static int most(int a, int b)
{
    return a > b ? a : b;
}

/* --- Which cells are where ------------------------------------------------------ */

/* Call something for all rows in the order in which they are shown. The first groups that are for
 * the head and the foot of the table go there, wherever they are in the file. */
static int find_rows(struct box *box, struct box **rows)
{
    int count = 0;
    for (int pass = 0; pass < 3; pass++) {
        for (struct box *child = box->first; child; child = child->next) {
            if (child->is_absolute || (child->is_header ? 0 : child->is_footer ? 2 : 1) != pass)
                continue;
            if (child->type == BOX_ROW) {
                if (rows)
                    rows[count] = child;
                count++;
            }
            for (struct box *row = child->first; row && child->type == BOX_ROW_GROUP;
                 row = row->next) {
                if (row->type != BOX_ROW || row->is_absolute)
                    continue;
                if (rows)
                    rows[count] = row;
                count++;
            }
        }
    }
    return count;
}

static void place_cells(struct table *table)
{
    static int busy[MAX_COLUMNS]; /* for how many rows a cell from above is still there */
    memset(busy, 0, sizeof(busy));
    int index = 0;
    for (int row = 0; row < table->row_count; row++) {
        int column = 0;
        for (struct box *box = table->rows[row]->first; box; box = box->next) {
            if (!box->is_cell || box->is_absolute)
                continue;
            while (column < MAX_COLUMNS && busy[column] > 0)
                column++;
            if (column == MAX_COLUMNS)
                break;
            int rows_left = table->row_count - row;
            struct cell *cell = &table->cells[index++];
            *cell = (struct cell){ box, row, column, box->row_span, box->column_span };
            if (cell->row_span == 0 || cell->row_span > rows_left)
                cell->row_span = rows_left;
            cell->column_span = least(cell->column_span, MAX_COLUMNS - column);
            for (int i = 0; i < cell->column_span; i++)
                busy[column + i] = cell->row_span;
            column += cell->column_span;
            table->column_count = most(table->column_count, column);
        }
        for (int i = 0; i < MAX_COLUMNS; i++)
            busy[i] -= busy[i] > 0;
    }
    table->cell_count = index;
}

/* The widths that are given for whole columns. */
static void read_columns(struct table *table, const struct node *node)
{
    int column = 0;
    for (const struct node *child = node ? node->first : NULL; child;
         child = child->first && child->name && child->tag == TAG_COLGROUP
                     ? child->first : node_skip(child, node)) {
        if (!child->name || child->tag != TAG_COL || !child->style)
            continue;
        const char *span = node_attribute(child, "span");
        struct size width = child->style->width;
        for (int count = span ? parse_int(span, 1) : 1;
             count > 0 && column < table->column_count; count--, column++) {
            if (width.kind != SIZE_LENGTH)
                continue;
            if (width.percent > 0)
                table->columns[column].percent = width.percent;
            else
                table->columns[column].fixed = size_in(width, 0);
        }
    }
}

static struct table *need_table(struct box *box)
{
    if (box->table)
        return box->table;
    struct table *table = layout_get(sizeof(*table));
    box->table = table;
    int count = find_rows(box, NULL), cells = 0;
    table->rows = layout_get((size_t)count * sizeof(table->rows[0]));
    table->row_count = find_rows(box, table->rows);
    for (int row = 0; row < count; row++) {
        for (const struct box *cell = table->rows[row]->first; cell; cell = cell->next)
            cells++;
    }
    table->cells = layout_get((size_t)cells * sizeof(table->cells[0]));
    place_cells(table);
    table->columns = layout_get((size_t)table->column_count * sizeof(table->columns[0]));
    for (int i = 0; i < table->column_count; i++)
        table->columns[i].fixed = -1;
    read_columns(table, box->node);

    const struct style *style = box->style;
    table->gap_x = table->edge_x = size_in(style->border_spacing_x, 0);
    table->gap_y = table->edge_y = size_in(style->border_spacing_y, 0);
    if (!style->collapse)
        return table;
    /* The borders of neighbours are at the same place, which they are if the cells overlap. */
    int x = 0, y = 0;
    for (int i = 0; i < table->cell_count; i++) {
        box_edges(table->cells[i].box, 0);
        x = most(x, table->cells[i].box->border[SIDE_LEFT]);
        y = most(y, table->cells[i].box->border[SIDE_TOP]);
    }
    table->gap_x = -x;
    table->gap_y = -y;
    table->edge_x = -least(x, size_in(style->border_width[SIDE_LEFT], 0));
    table->edge_y = -least(y, size_in(style->border_width[SIDE_TOP], 0));
    return table;
}

/* --- Columns --------------------------------------------------------------------- */

/* The columns of a cell that has several are widened evenly if it needs more. */
static void widen(struct table *table, const struct cell *cell, int least_width, int wide)
{
    struct column *columns = table->columns + cell->column;
    int count = cell->column_span, gaps = (count - 1) * table->gap_x;
    int has_least = gaps, has_wide = gaps;
    for (int i = 0; i < count; i++) {
        has_least += columns[i].least;
        has_wide += columns[i].wide;
    }
    int more_least = most(least_width - has_least, 0), more_wide = most(wide - has_wide, 0);
    for (int i = 0; i < count; i++) {
        int left = count - i, part = more_least / left, part_wide = more_wide / left;
        columns[i].least += part;
        columns[i].wide = most(columns[i].wide + part_wide, columns[i].least);
        more_least -= part;
        more_wide -= part_wide;
    }
}

static void measure_columns(struct table *table)
{
    for (int pass = 0; pass < 2; pass++) { /* those that are in just one column come first */
        for (int i = 0; i < table->cell_count; i++) {
            const struct cell *cell = &table->cells[i];
            if ((cell->column_span > 1) != (pass == 1))
                continue;
            box_measure(cell->box);
            if (cell->column_span > 1) {
                widen(table, cell, cell->box->min_content, cell->box->max_content);
                continue;
            }
            struct column *column = &table->columns[cell->column];
            column->least = most(column->least, cell->box->min_content);
            column->wide = most(column->wide, cell->box->max_content);
            struct size width = cell->box->style->width;
            if (width.kind != SIZE_LENGTH || cell->box->is_anonymous)
                continue;
            box_edges(cell->box, 0);
            if (width.percent > 0)
                column->percent = most(column->percent, width.percent);
            else
                column->fixed = most(column->fixed, box_wanted_width(cell->box, 0));
        }
    }
}

static int gaps_of(const struct table *table)
{
    return table->column_count > 0
               ? (table->column_count - 1) * table->gap_x + 2 * table->edge_x : 0;
}

void table_measure(struct box *box)
{
    struct table *table = need_table(box);
    measure_columns(table);
    int gaps = gaps_of(table), percent = 0;
    int64_t whole = 0; /* the width at which each percentage is enough */
    box->min_content = box->max_content = gaps;
    for (int i = 0; i < table->column_count; i++) {
        const struct column *column = &table->columns[i];
        box->min_content += column->least;
        box->max_content += most(column->least, column->fixed >= 0 ? column->fixed : column->wide);
        if (column->percent > 0 && percent + column->percent <= 100 * SIZE_UNIT) {
            int64_t needed = (int64_t)column->wide * 100 * SIZE_UNIT / column->percent;
            whole = needed > whole ? needed : whole;
            percent += column->percent;
        }
    }
    if (whole > 10000)
        whole = 10000;
    box->max_content = most(box->max_content, (int)whole + gaps);
    for (struct box *child = box->first; child; child = child->next) {
        if (!child->is_caption)
            continue;
        box_measure(child);
        box->min_content = most(box->min_content, child->min_content);
    }
    box->min_content = most(box->min_content, 0);
}

/* Give the columns more than they want, by what kind of column can take it best. */
static void distribute(struct table *table, int more)
{
    int64_t weight = 0;
    bool has_free = false, has_wide = false;
    for (int i = 0; i < table->column_count; i++) {
        const struct column *column = &table->columns[i];
        has_free |= column->fixed < 0 && column->percent == 0;
        has_wide |= column->fixed < 0 && column->percent == 0 && column->wide > 0;
    }
#define WEIGHT(c) (has_wide ? ((c)->fixed < 0 && (c)->percent == 0 ? (c)->wide : 0) \
                   : has_free ? (c)->fixed < 0 && (c)->percent == 0 : most((c)->width, 1))
    for (int i = 0; i < table->column_count; i++)
        weight += WEIGHT(&table->columns[i]);
    for (int i = 0; i < table->column_count && weight > 0; i++) {
        struct column *column = &table->columns[i];
        int64_t own = WEIGHT(column);
        int part = (int)(more * own / weight);
        column->width += part;
        more -= part;
        weight -= own;
    }
#undef WEIGHT
}

static void choose_widths(struct table *table, int available)
{
    int64_t wanted = 0, needed = 0;
    int percent = 0;
    for (int i = 0; i < table->column_count; i++) {
        struct column *column = &table->columns[i];
        column->width = most(column->fixed >= 0 ? column->fixed : column->wide, column->least);
        if (column->percent > 0) {
            int part = least(column->percent, 100 * SIZE_UNIT - percent);
            percent += part;
            column->width = most((int)((int64_t)available * part / (100 * SIZE_UNIT)),
                                 column->least);
        }
        wanted += column->width;
        needed += column->least;
    }
    if (wanted <= available) {
        distribute(table, (int)(available - wanted));
    } else {
        int64_t room = available > needed ? available - needed : 0, more = wanted - needed;
        for (int i = 0; i < table->column_count && more > 0; i++) {
            struct column *column = &table->columns[i];
            int64_t own = column->width - column->least, part = own * room / more;
            column->width = column->least + (int)part;
            room -= part;
            more -= own;
        }
    }
    int x = table->edge_x;
    for (int i = 0; i < table->column_count; i++) {
        table->columns[i].x = x;
        x += table->columns[i].width + table->gap_x;
    }
}

/* --- Rows -------------------------------------------------------------------------- */

static int layout_captions(struct box *box, int x, int y, int width, bool at_bottom)
{
    int height = 0;
    for (struct box *child = box->first; child; child = child->next) {
        if (!child->is_caption || child->is_absolute ||
            (bool)child->style->caption_bottom != at_bottom)
            continue;
        box_edges(child, width);
        box_layout_alone(child, width, -1);
        child->x = x;
        child->y = y + height + child->margin[SIDE_TOP];
        height += child->height + child->margin[SIDE_TOP] + child->margin[SIDE_BOTTOM];
    }
    return height;
}

/* Move what is in a cell to where it should be, if the cell is higher than that. */
static void align_cell(struct box *cell, int height)
{
    int free = height - cell->height;
    if (free > 0 && cell->style->vertical == VERTICAL_MIDDLE)
        box_shift_content(cell, free / 2);
    else if (free > 0 && cell->style->vertical == VERTICAL_BOTTOM)
        box_shift_content(cell, free);
    cell->height = height;
    cell->laid_width = -2; /* it would have to be done again */
}

static void choose_heights(const struct table *table, int heights[])
{
    for (int row = 0; row < table->row_count; row++) {
        struct size height = table->rows[row]->style->height;
        if (height.kind == SIZE_LENGTH && height.percent == 0 && !table->rows[row]->is_anonymous)
            heights[row] = most(size_in(height, 0), 0);
    }
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < table->cell_count; i++) {
            const struct cell *cell = &table->cells[i];
            if ((cell->row_span > 1) != (pass == 1))
                continue;
            if (pass == 0) {
                heights[cell->row] = most(heights[cell->row], cell->box->height);
                continue;
            }
            int height = (cell->row_span - 1) * table->gap_y;
            for (int row = 0; row < cell->row_span; row++)
                height += heights[cell->row + row];
            heights[cell->row + cell->row_span - 1] += most(cell->box->height - height, 0);
        }
    }
}

/* Put the boxes for groups around their rows. */
static void place_groups(struct box *box, int x, int width)
{
    for (struct box *group = box->first; group; group = group->next) {
        if (group->type != BOX_ROW_GROUP)
            continue;
        int top = INT32_MAX, bottom = INT32_MIN;
        for (struct box *row = group->first; row; row = row->next) {
            if (row->is_absolute)
                continue;
            top = least(top, row->y);
            bottom = most(bottom, row->y + row->height);
        }
        group->x = x;
        group->y = top == INT32_MAX ? 0 : top;
        group->width = width;
        group->height = top == INT32_MAX ? 0 : bottom - top;
        for (struct box *row = group->first; row; row = row->next) {
            row->x = 0;
            row->y -= group->y;
        }
    }
}

int table_layout(struct box *box, int width, int height)
{
    struct table *table = need_table(box);
    box_measure(box);
    int left = box->border[SIDE_LEFT] + box->padding[SIDE_LEFT];
    int start = box->border[SIDE_TOP] + box->padding[SIDE_TOP];
    int extra = box->border[SIDE_LEFT] + box->border[SIDE_RIGHT] + box->padding[SIDE_LEFT] +
                box->padding[SIDE_RIGHT];
    int captions = layout_captions(box, 0, 0, width + extra, false);
    table->top = captions;
    choose_widths(table, width - gaps_of(table));
    for (int i = 0; i < table->cell_count; i++) {
        struct cell *cell = &table->cells[i];
        const struct column *first = &table->columns[cell->column];
        const struct column *last = first + cell->column_span - 1;
        box_edges(cell->box, width);
        cell->box->laid_width = -2;
        box_layout_alone(cell->box, last->x + last->width - first->x, -1);
    }

    int *heights = layout_get((size_t)table->row_count * sizeof(heights[0]));
    choose_heights(table, heights);
    int content = table->row_count > 0 ? (table->row_count - 1) * table->gap_y + 2 * table->edge_y
                                       : 0;
    for (int row = 0; row < table->row_count; row++)
        content += heights[row];
    if (height > content + captions) {
        int more = height - content - captions;
        for (int row = 0; row < table->row_count; row++) {
            int part = more / (table->row_count - row);
            heights[row] += part;
            more -= part;
        }
        content = height - captions;
    }

    int y = start + captions + table->edge_y;
    int row_width = width - 2 * table->edge_x;
    for (int row = 0; row < table->row_count; row++) {
        struct box *line = table->rows[row];
        line->x = left + table->edge_x;
        line->y = y;
        line->width = row_width;
        line->height = heights[row];
        y += heights[row] + table->gap_y;
    }
    for (int i = 0; i < table->cell_count; i++) {
        struct cell *cell = &table->cells[i];
        int whole = (cell->row_span - 1) * table->gap_y;
        for (int row = 0; row < cell->row_span; row++)
            whole += heights[cell->row + row];
        align_cell(cell->box, whole);
        cell->box->x = table->columns[cell->column].x - table->edge_x;
        cell->box->y = 0;
        const struct box *line = table->rows[cell->row];
        if (cell->row == 0 && cell->box->first_baseline >= 0 && box->first_baseline < 0)
            box->first_baseline = box->baseline = line->y + cell->box->first_baseline;
    }
    place_groups(box, left + table->edge_x, row_width);
    int below = box->border[SIDE_BOTTOM] + box->padding[SIDE_BOTTOM];
    table->bottom = start + captions + content + below;
    return captions + content + layout_captions(box, 0, table->bottom, width + extra, true);
}

void table_frame(const struct box *box, int *y, int *height)
{
    *y = box->table ? box->table->top : 0;
    *height = box->table ? box->table->bottom - box->table->top : box->height;
}
