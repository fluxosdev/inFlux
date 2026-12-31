#include "document.h"

/* Changes of a few characters have room for more, so that they can be undone together. */
#define MERGE_ROOM 64

/* The oldest changes are forgotten when all together need more than the first size, until there is
 * only the second one left. */
#define MAX_CHANGES_SIZE  (16ul * 1024 * 1024)
#define KEPT_CHANGES_SIZE (12ul * 1024 * 1024)

#define NOWHERE SIZE_MAX

struct change {
    struct change *next; /* the one before it, or for those that are undone, the one after it */
    uint64_t serial;     /* identifies the text as it is after this change */
    enum change_kind kind;
    size_t at, removed, inserted, room;
    char text[]; /* what has been removed, and then what has been inserted */
};

/* --- Characters ------------------------------------------------------------ */

/* Whether this byte only continues a character. */
static bool is_continuation(char c)
{
    return (c & 0xC0) == 0x80;
}

int document_advance(char c, int column)
{
    if (is_continuation(c) || c == '\r' || c == '\n')
        return column;
    return column + (c == '\t' ? DOCUMENT_TAB - column % DOCUMENT_TAB : 1);
}

/* Whether a position is within a character. */
static bool is_inside(const struct document *document, size_t at)
{
    if (at == 0 || at >= document->length)
        return false;
    char c = document->text[at];
    return is_continuation(c) || (c == '\n' && document->text[at - 1] == '\r');
}

size_t document_next(const struct document *document, size_t at)
{
    if (at >= document->length)
        return document->length;
    do {
        at++;
    } while (is_inside(document, at));
    return at;
}

size_t document_previous(const struct document *document, size_t at)
{
    if (at == 0)
        return 0;
    do {
        at--;
    } while (is_inside(document, at));
    return at;
}

/* --- Rows ------------------------------------------------------------------ */

/* Find the start of the next row, or NOWHERE. Rows end after a blank if possible, and one that does
 * not fit any more still belongs to the row before it. Where a row starts only depends on where the
 * one before it does, and on the text from there on. */
static size_t next_row(const struct document *document, size_t start)
{
    size_t after_blank = start;
    int column = 0;
    for (size_t at = start; at < document->length; at++) {
        char c = document->text[at];
        if (c == '\n')
            return at + 1;
        int next = document_advance(c, column);
        if (next == column)
            continue;
        if (column > document->columns || (column == document->columns && c != ' '))
            return after_blank > start ? after_blank : at;
        if (c == ' ' || c == '\t')
            after_blank = at + 1;
        column = next;
    }
    return NOWHERE;
}

static bool reserve_rows(struct document *document, int count)
{
    if (count <= document->row_room)
        return true;
    int room = count + count / 2 + 64;
    uint32_t *rows = malloc((size_t)room * sizeof(*rows));
    if (!rows)
        return false;
    if (document->row_count > 0)
        memcpy(rows, document->rows, (size_t)document->row_count * sizeof(*rows));
    free(document->rows);
    document->rows = rows;
    document->row_room = room;
    return true;
}

/* Find all rows. */
static bool find_rows(struct document *document)
{
    int count = 0;
    for (size_t at = 0; at != NOWHERE; at = next_row(document, at))
        count++;
    if (!reserve_rows(document, count))
        return false;
    document->row_count = count;
    size_t at = 0;
    for (int i = 0; i < count; i++, at = next_row(document, at))
        document->rows[i] = (uint32_t)at;
    return true;
}

/* Correct the rows after a change of the text. Returns false without having done anything if there
 * is not enough memory. */
static bool update_rows(struct document *document, size_t at, size_t removed, size_t inserted)
{
    /* The row with the change can now start somewhere else, if a word fits into the one before it
     * or does not any more, but no other one above it. */
    int first = document_row(document, at);
    if (first > 0)
        first--;

    /* Go on until a row starts at the same place as before, as all others then do too. */
    int count = 0, same = first + 1;
    size_t start = document->rows[first];
    while ((start = next_row(document, start)) != NOWHERE) {
        if (start >= at + inserted) {
            size_t before = start - inserted + removed;
            while (same < document->row_count && document->rows[same] < before)
                same++;
            if (same < document->row_count && document->rows[same] == before)
                break;
        }
        count++;
    }
    if (start == NOWHERE)
        same = document->row_count;

    int rest = document->row_count - same;
    if (!reserve_rows(document, first + 1 + count + rest))
        return false;
    uint32_t *rows = document->rows + first + 1;
    memmove(rows + count, document->rows + same, (size_t)rest * sizeof(*rows));
    for (int i = count; i < count + rest; i++)
        rows[i] = (uint32_t)(rows[i] - removed + inserted);
    start = document->rows[first];
    for (int i = 0; i < count; i++)
        rows[i] = (uint32_t)(start = next_row(document, start));
    document->row_count = first + 1 + count + rest;
    return true;
}

int document_row(const struct document *document, size_t at)
{
    int low = 0, high = document->row_count - 1;
    while (low < high) { /* find the last one that does not start after it */
        int middle = low + (high - low + 1) / 2;
        if (document->rows[middle] <= at)
            low = middle;
        else
            high = middle - 1;
    }
    return low;
}

size_t document_row_start(const struct document *document, int row)
{
    return document->rows[row];
}

size_t document_row_end(const struct document *document, int row)
{
    if (row == document->row_count - 1)
        return document->length;
    return document_previous(document, document->rows[row + 1]);
}

int document_column(const struct document *document, size_t at)
{
    int column = 0;
    for (size_t i = document->rows[document_row(document, at)]; i < at; i++)
        column = document_advance(document->text[i], column);
    return column;
}

size_t document_at(const struct document *document, int row, int column)
{
    size_t at = document->rows[row], end = document_row_end(document, row);
    int left = 0;
    while (at < end) {
        int right = document_advance(document->text[at], left);
        if (column - left < right - column || column <= left)
            break;
        at = document_next(document, at);
        left = right;
    }
    return at;
}

int document_set_columns(struct document *document, int columns)
{
    int before = document->columns;
    if (columns == before)
        return 0;
    document->columns = columns;
    if (find_rows(document))
        return 0;
    document->columns = before;
    return -ENOMEM;
}

/* --- Lines ----------------------------------------------------------------- */

int document_line(struct document *document, size_t at)
{
    for (; document->line_position < at; document->line_position++)
        document->line_number += document->text[document->line_position] == '\n';
    while (document->line_position > at)
        document->line_number -= document->text[--document->line_position] == '\n';
    return document->line_number;
}

/* --- Changing the text ----------------------------------------------------- */

static bool reserve_text(struct document *document, size_t length)
{
    if (length <= document->room)
        return true;
    size_t room = length + length / 4 + 4096;
    char *text = malloc(room);
    if (!text)
        return false;
    if (document->length > 0)
        memcpy(text, document->text, document->length);
    free(document->text);
    document->text = text;
    document->room = room;
    return true;
}

static void exchange(struct document *document, size_t at, size_t removed, const char *text,
                     size_t inserted)
{
    size_t rest = document->length - at - removed;
    if (rest > 0 && removed != inserted)
        memmove(document->text + at + inserted, document->text + at + removed, rest);
    if (inserted > 0)
        memcpy(document->text + at, text, inserted);
    document->length = at + inserted + rest;
}

/* Put `text` in the place of `old`. There has to be enough room for that. If there is not enough
 * memory for the rows, nothing changes. */
static bool apply(struct document *document, size_t at, const char *old, size_t removed,
                  const char *text, size_t inserted)
{
    document_line(document, at); /* what follows is not the same any more */
    exchange(document, at, removed, text, inserted);
    if (update_rows(document, at, removed, inserted))
        return true;
    exchange(document, at, inserted, old, removed);
    return false;
}

/* --- Changes that can be undone -------------------------------------------- */

static size_t change_size(const struct change *change)
{
    return sizeof(*change) + change->room;
}

static uint64_t current_serial(const struct document *document)
{
    return document->done ? document->done->serial : document->base_serial;
}

static void free_changes(struct document *document, struct change **list)
{
    while (*list) {
        struct change *change = *list;
        *list = change->next;
        document->changes_size -= change_size(change);
        free(change);
    }
}

static void forget_oldest(struct document *document)
{
    if (document->changes_size <= MAX_CHANGES_SIZE)
        return;
    struct change *last = document->done; /* that is kept, no matter how large it is */
    size_t size = change_size(last);
    while (last->next && size + change_size(last->next) <= KEPT_CHANGES_SIZE) {
        last = last->next;
        size += change_size(last);
    }
    if (last->next)
        document->base_serial = last->next->serial;
    free_changes(document, &last->next);
}

/* Whether a change can become a part of the last one. */
static bool can_merge(const struct document *document, size_t at, size_t removed, const char *text,
                      size_t inserted, enum change_kind kind)
{
    const struct change *last = document->done;
    if (!last || document->undone || kind == CHANGE_OTHER || last->kind != kind ||
        last->serial == document->saved_serial ||
        last->removed + last->inserted + removed + inserted > last->room)
        return false;
    if (kind == CHANGE_ERASED)
        return inserted == 0 && (at == last->at || at + removed == last->at);
    if (removed > 0 || inserted == 0 || at != last->at + last->inserted)
        return false;
    /* Only up to the next word. */
    char before = last->text[last->removed + last->inserted - 1];
    return before != '\n' && (before != ' ' || text[0] == ' ');
}

static void merge(struct change *last, size_t at, const char *old, size_t removed,
                  const char *text, size_t inserted)
{
    if (last->kind == CHANGE_TYPED) {
        memcpy(last->text + last->removed + last->inserted, text, inserted);
        last->inserted += inserted;
        return;
    }
    if (at == last->at) { /* the Delete key */
        memcpy(last->text + last->removed, old, removed);
    } else { /* Backspace */
        memmove(last->text + removed, last->text, last->removed);
        memcpy(last->text, old, removed);
        last->at = at;
    }
    last->removed += removed;
}

int document_replace(struct document *document, size_t at, size_t removed, const char *text,
                     size_t inserted, enum change_kind kind)
{
    if (removed == 0 && inserted == 0)
        return 0;
    size_t length = document->length - removed + inserted;
    if (length > DOCUMENT_MAX_SIZE)
        return -EFBIG;
    if (!reserve_text(document, length))
        return -ENOMEM;

    if (can_merge(document, at, removed, text, inserted, kind)) {
        char old[MERGE_ROOM * 2];
        memcpy(old, document->text + at, removed);
        if (!apply(document, at, old, removed, text, inserted))
            return -ENOMEM;
        merge(document->done, at, old, removed, text, inserted);
        return 0;
    }

    size_t room = removed + inserted;
    if (kind != CHANGE_OTHER && room < MERGE_ROOM)
        room = MERGE_ROOM;
    struct change *change = malloc(sizeof(*change) + room);
    if (!change)
        return -ENOMEM;
    *change = (struct change){
        .kind = kind,
        .at = at,
        .removed = removed,
        .inserted = inserted,
        .room = room,
    };
    if (removed > 0)
        memcpy(change->text, document->text + at, removed);
    if (inserted > 0)
        memcpy(change->text + removed, text, inserted);
    if (!apply(document, at, change->text, removed, text, inserted)) {
        free(change);
        return -ENOMEM;
    }
    free_changes(document, &document->undone);
    change->serial = ++document->last_serial;
    change->next = document->done;
    document->done = change;
    document->changes_size += change_size(change);
    forget_oldest(document);
    return 0;
}

static void move_first(struct change **from, struct change **to)
{
    struct change *change = *from;
    *from = change->next;
    change->next = *to;
    *to = change;
}

int document_undo(struct document *document, size_t *start, size_t *end)
{
    const struct change *change = document->done;
    if (!change)
        return 0;
    if (!apply(document, change->at, change->text + change->removed, change->inserted,
               change->text, change->removed))
        return -ENOMEM;
    *start = change->at;
    *end = change->at + change->removed;
    move_first(&document->done, &document->undone);
    return 1;
}

int document_redo(struct document *document, size_t *start, size_t *end)
{
    const struct change *change = document->undone;
    if (!change)
        return 0;
    if (!apply(document, change->at, change->text, change->removed,
               change->text + change->removed, change->inserted))
        return -ENOMEM;
    *start = change->at;
    *end = change->at + change->inserted;
    move_first(&document->undone, &document->done);
    return 1;
}

bool document_is_modified(const struct document *document)
{
    return current_serial(document) != document->saved_serial;
}

void document_saved(struct document *document)
{
    document->saved_serial = current_serial(document);
}

/* --- Everything else ------------------------------------------------------- */

int document_init(struct document *document, char *text, size_t length, int columns)
{
    *document = (struct document){
        .text = text,
        .length = length,
        .room = length,
        .columns = columns,
    };
    return find_rows(document) ? 0 : -ENOMEM;
}

void document_free(struct document *document)
{
    free_changes(document, &document->done);
    free_changes(document, &document->undone);
    free(document->rows);
    free(document->text);
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

bool document_matches(const struct document *document, size_t at, const char *text)
{
    for (; *text; text++, at++) {
        if (at >= document->length || lower(document->text[at]) != lower(*text))
            return false;
    }
    return true;
}

bool document_find(const struct document *document, const char *text, size_t from, size_t *found)
{
    size_t size = strlen(text);
    if (size == 0 || size > document->length)
        return false;
    size_t places = document->length - size + 1;
    for (size_t i = 0; i < places; i++) {
        size_t at = from < places ? (from + i) % places : i;
        if (document_matches(document, at, text)) {
            *found = at;
            return true;
        }
    }
    return false;
}

int document_replace_all(struct document *document, const char *wanted, const char *text,
                         size_t *position)
{
    size_t removed = strlen(wanted), inserted = strlen(text);
    size_t start = 0, end = 0; /* of the first and last one */
    int count = 0;
    for (size_t at = 0; removed > 0 && at < document->length;) {
        if (!document_matches(document, at, wanted)) {
            at++;
            continue;
        }
        if (count++ == 0)
            start = at;
        at += removed;
        end = at;
    }
    if (count == 0)
        return 0;

    size_t kept = end - start - (size_t)count * removed;
    size_t length = kept + (size_t)count * inserted;
    if (document->length - (end - start) + length > DOCUMENT_MAX_SIZE)
        return -EFBIG;
    char *result = malloc(length + 1);
    if (!result)
        return -ENOMEM;
    size_t to = 0, moved = *position > end ? *position - (end - start) + length : *position;
    for (size_t at = start; at < end;) {
        bool matches = document_matches(document, at, wanted);
        size_t next = at + (matches ? removed : 1);
        if (matches) {
            memcpy(result + to, text, inserted);
            to += inserted;
        } else {
            result[to++] = document->text[at];
        }
        if (*position > at && *position <= next)
            moved = start + to;
        at = next;
    }
    int error = document_replace(document, start, end - start, result, length, CHANGE_OTHER);
    free(result);
    if (error)
        return error;
    *position = moved;
    return count;
}
