#pragma once

#include <influx.h>

/*
 * The text in an editor: how it is divided into rows of a certain width, and what can be undone.
 * Positions are in bytes. The text is UTF-8, but anything else is kept as it is.
 */

#define DOCUMENT_MAX_SIZE (4 * 1024 * 1024)
#define DOCUMENT_TAB      8 /* columns */

struct change;

struct document {
    char *text;
    size_t length, room;

    uint32_t *rows; /* where each one starts; there always is one */
    int row_count, row_room;
    int columns;

    size_t line_position; /* a place in the text, and how many lines end before it */
    int line_number;

    struct change *done, *undone; /* the last one of each comes first */
    size_t changes_size;
    uint64_t last_serial, base_serial, saved_serial;
};

/* What a change is, as several small ones in a row are undone together. */
enum change_kind {
    CHANGE_TYPED,
    CHANGE_ERASED,
    CHANGE_OTHER,
};

/* Start with a text from malloc(), which then belongs to the document, or with NULL for an empty
 * one. Returns 0 or an error, and then the text is not taken. */
int document_init(struct document *document, char *text, size_t length, int columns);
void document_free(struct document *document);

/* Change the width. Without enough memory, everything stays as it was. */
int document_set_columns(struct document *document, int columns);

/* Put a new text in the place of `removed` bytes. Returns 0, or an error if nothing was changed. */
int document_replace(struct document *document, size_t at, size_t removed, const char *text,
                     size_t inserted, enum change_kind kind);

/* These return 1, or 0 if there is nothing to undo, or an error. What has appeared is then between
 * the two positions. */
int document_undo(struct document *document, size_t *start, size_t *end);
int document_redo(struct document *document, size_t *start, size_t *end);

/* Whether there is a difference to what has been saved, which is the text at the start at first. */
bool document_is_modified(const struct document *document);
void document_saved(struct document *document);

/* The start of the character after or before a position. The end of a line counts as one, also
 * if it is "\r\n". */
size_t document_next(const struct document *document, size_t at);
size_t document_previous(const struct document *document, size_t at);

/* The row of a position, and the first and last position in a row. */
int document_row(const struct document *document, size_t at);
size_t document_row_start(const struct document *document, int row);
size_t document_row_end(const struct document *document, int row);

/* The column after a character that starts in the given one. */
int document_advance(char c, int column);

/* Convert between a position in a row and a column. The latter finds the closest one. */
int document_column(const struct document *document, size_t at);
size_t document_at(const struct document *document, int row, int column);

/* The number of the line that a position is in, counted from 0. Unlike a row, a line only ends
 * where the text says so. */
int document_line(struct document *document, size_t at);

/* Whether a text is at a position. The case of the letters A to Z does not matter. */
bool document_matches(const struct document *document, size_t at, const char *text);

/* Find a text from a position on, or else from the start on. Returns false if it is nowhere. */
bool document_find(const struct document *document, const char *text, size_t from, size_t *found);

/* Put a text in the place of another one wherever that is, as one change. Returns how many times
 * that was, or an error if nothing was changed. `position` stays at the same place in the text. */
int document_replace_all(struct document *document, const char *wanted, const char *text,
                         size_t *position);
