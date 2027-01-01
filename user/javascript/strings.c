#include "engine.h"
#include "lib/unicode.h"

/* Text: strings, the atoms among them, and putting texts together. */

#define MAX_INSIDE (MAX_CELL - sizeof(struct js_string))
#define MIN_SPLIT  64 /* shorter ones are copied at once when they are joined */

static struct {
    struct js_string **lists;
    uint32_t count, size; /* the latter is a power of two */
} atoms;

/* --- Making strings -------------------------------------------------------------- */

struct js_string *js_string_new(size_t length, bool is_wide)
{
    if (length > MAX_LENGTH)
        js_throw(JS_RANGE_ERROR, "the text is too long");
    size_t size = (length + 1) << is_wide;
    bool is_outside = size > MAX_INSIDE;
    struct js_string *string = js_cell_get(KIND_STRING,
                                           sizeof(*string) + (is_outside ? 0 : size));
    string->index = NO_INDEX;
    string->is_wide = is_wide;
    string->bytes = is_outside ? js_memory_get(size) : string->inside;
    string->is_outside = is_outside;
    string->length = (uint32_t)length;
    if (is_wide)
        string->units[length] = 0;
    else
        string->bytes[length] = '\0';
    return string;
}

/* Read a character. What is not valid is one of its own for each byte. */
static uint32_t decode(const char **at, const char *end)
{
    const uint8_t *text = (const uint8_t *)*at;
    uint32_t c = text[0];
    int more = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : c >= 0xE0 && c < 0xF0 ? 2
             : c >= 0xF0 && c < 0xF5 ? 3 : -1;
    if (more < 0 || end - *at <= more) {
        ++*at;
        return REPLACEMENT_CHARACTER;
    }
    if (more > 0)
        c &= 0x3Fu >> more;
    for (int i = 1; i <= more; i++) {
        if ((text[i] & 0xC0) != 0x80) {
            ++*at;
            return REPLACEMENT_CHARACTER;
        }
        c = c << 6 | (text[i] & 0x3F);
    }
    *at += more + 1;
    bool is_valid = c < 0x80 || (c >= 0x80 && more == 1) || (c >= 0x800 && more == 2) ||
                    (c >= 0x10000 && c <= 0x10FFFF);
    return is_valid ? c : REPLACEMENT_CHARACTER;
}

struct js_string *js_string_from(const char *text, size_t length)
{
    const char *end = text + length;
    size_t ascii = 0;
    while (ascii < length && (uint8_t)text[ascii] < 0x80)
        ascii++;
    if (ascii == length) {
        struct js_string *string = js_string_new(length, false);
        memcpy(string->bytes, text, length);
        return string;
    }
    size_t count = ascii;
    for (const char *at = text + ascii; at < end;)
        count += decode(&at, end) >= 0x10000 ? 2 : 1;
    struct js_string *string = js_string_new(count, true);
    uint16_t *unit = string->units;
    for (const char *at = text; at < end;) {
        uint32_t c = decode(&at, end);
        if (c >= 0x10000) {
            *unit++ = (uint16_t)(0xD800 + ((c - 0x10000) >> 10));
            *unit++ = (uint16_t)(0xDC00 + (c & 0x3FF));
        } else {
            *unit++ = (uint16_t)c;
        }
    }
    return string;
}

struct js_string *js_string_from_units(const uint16_t *units, size_t length)
{
    bool is_wide = false;
    for (size_t i = 0; i < length && !is_wide; i++)
        is_wide = units[i] >= 0x80;
    struct js_string *string = js_string_new(length, is_wide);
    for (size_t i = 0; i < length && !is_wide; i++)
        string->bytes[i] = (char)units[i];
    if (is_wide)
        memcpy(string->units, units, length * sizeof(units[0]));
    return string;
}

struct js_string *js_string_from_unit(uint16_t unit)
{
    if (unit < 0x80) /* most of these are there already */
        return js_atom(&(char){ (char)unit }, 1);
    return js_string_from_units(&unit, 1);
}

struct js_string *js_string_part(struct js_string *string, size_t start, size_t length)
{
    js_string_whole(string);
    if (length == 0)
        return js.names.empty;
    if (length == string->length)
        return string;
    if (string->is_wide)
        return js_string_from_units(string->units + start, length);
    if (length == 1)
        return js_string_from_unit((uint8_t)string->bytes[start]);
    struct js_string *part = js_string_new(length, false);
    memcpy(part->bytes, string->bytes + start, length);
    return part;
}

/* Copy all characters to a place in one that is at least as wide. */
static void copy_to(struct js_string *target, size_t at, const struct js_string *string)
{
    if (!target->is_wide) {
        memcpy(target->bytes + at, string->bytes, string->length);
    } else if (string->is_wide) {
        memcpy(target->units + at, string->units, string->length * sizeof(uint16_t));
    } else {
        for (size_t i = 0; i < string->length; i++)
            target->units[at + i] = (uint8_t)string->bytes[i];
    }
}

struct js_string *js_string_join(struct js_string *a, struct js_string *b)
{
    if (a->length == 0)
        return b;
    if (b->length == 0)
        return a;
    size_t length = (size_t)a->length + b->length;
    bool is_wide = a->is_wide || b->is_wide;
    if (length < MIN_SPLIT) {
        struct js_string *string = js_string_new(length, is_wide);
        copy_to(string, 0, js_string_whole(a));
        copy_to(string, a->length, js_string_whole(b));
        return string;
    }
    if (length > MAX_LENGTH)
        js_throw(JS_RANGE_ERROR, "the text is too long");
    struct js_string *string = js_cell_get(KIND_STRING, sizeof(*string));
    string->index = NO_INDEX;
    string->is_wide = is_wide;
    string->is_split = true;
    string->length = (uint32_t)length;
    string->left = a;
    string->right = b;
    return string;
}

struct js_string *js_string_whole(struct js_string *string)
{
    if (!string->is_split)
        return string;
    size_t size = ((size_t)string->length + 1) << string->is_wide;
    struct js_string result = *string;
    result.bytes = js_memory_get(size);
    result.is_split = false;
    result.is_outside = true;

    /* From the end to the start, as most of them grow at the end. */
    size_t count = 0, room = 32, at = string->length;
    const struct js_string **parts = js_memory_get(room * sizeof(*parts));
    parts[count++] = string;
    while (count > 0) {
        const struct js_string *part = parts[--count];
        if (!part->is_split) {
            at -= part->length;
            copy_to(&result, at, part);
            continue;
        }
        if (count + 2 > room) {
            parts = js_memory_resize(parts, room * sizeof(*parts), 2 * room * sizeof(*parts));
            room *= 2;
        }
        parts[count++] = part->left;
        parts[count++] = part->right;
    }
    js_memory_free(parts, room * sizeof(*parts));
    if (result.is_wide)
        result.units[result.length] = 0;
    else
        result.bytes[result.length] = '\0';
    *string = result;
    return string;
}

/* --- Comparing ------------------------------------------------------------------- */

bool js_string_equal(struct js_string *a, struct js_string *b)
{
    if (a == b)
        return true;
    if (a->length != b->length || a->is_wide != b->is_wide || (a->is_atom && b->is_atom))
        return false;
    js_string_whole(a);
    js_string_whole(b);
    return memcmp(a->bytes, b->bytes, (size_t)a->length << a->is_wide) == 0;
}

int js_string_compare(struct js_string *a, struct js_string *b)
{
    js_string_whole(a);
    js_string_whole(b);
    for (size_t i = 0; i < a->length && i < b->length; i++) {
        int difference = js_unit(a, i) - js_unit(b, i);
        if (difference != 0)
            return difference;
    }
    return a->length < b->length ? -1 : a->length > b->length;
}

static bool is_at(const struct js_string *string, const struct js_string *wanted, size_t position)
{
    if (!string->is_wide)
        return memcmp(string->bytes + position, wanted->bytes, wanted->length) == 0;
    for (size_t i = 0; i < wanted->length; i++) {
        if (string->units[position + i] != js_unit(wanted, i))
            return false;
    }
    return true;
}

int64_t js_string_find(struct js_string *string, struct js_string *wanted, size_t from)
{
    js_string_whole(string);
    js_string_whole(wanted);
    if (wanted->is_wide && !string->is_wide)
        return -1;
    if (wanted->length == 0)
        return from <= string->length ? (int64_t)from : string->length;
    uint16_t first = js_unit(wanted, 0);
    for (size_t i = from; i + wanted->length <= string->length; i++) {
        if (js_unit(string, i) == first && is_at(string, wanted, i))
            return (int64_t)i;
    }
    return -1;
}

int64_t js_string_find_last(struct js_string *string, struct js_string *wanted, size_t from)
{
    js_string_whole(string);
    js_string_whole(wanted);
    if ((wanted->is_wide && !string->is_wide) || wanted->length > string->length)
        return -1;
    size_t last = string->length - wanted->length;
    for (size_t i = from < last ? from : last;; i--) {
        if (is_at(string, wanted, i))
            return (int64_t)i;
        if (i == 0)
            return -1;
    }
}

/* --- Atoms ------------------------------------------------------------------------- */

/* The number if it is written like an index: without anything else, and no 0 before it. */
static uint32_t find_index(const struct js_string *string)
{
    uint64_t index = 0;
    if (string->is_wide || string->length == 0 || string->length > 10 ||
        (string->bytes[0] == '0' && string->length > 1))
        return NO_INDEX;
    for (size_t i = 0; i < string->length; i++) {
        char c = string->bytes[i];
        if (c < '0' || c > '9')
            return NO_INDEX;
        index = index * 10 + (uint64_t)(c - '0');
    }
    return index < NO_INDEX ? (uint32_t)index : NO_INDEX;
}

static uint32_t hash_bytes(const void *data, size_t size)
{
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < size; i++)
        hash = (hash ^ ((const uint8_t *)data)[i]) * 16777619u;
    return hash ^ hash >> 15;
}

static void grow_atoms(void)
{
    uint32_t size = atoms.size ? 2 * atoms.size : 1024;
    struct js_string **lists = js_memory_get(size * sizeof(*lists));
    memset(lists, 0, size * sizeof(*lists));
    for (uint32_t i = 0; i < atoms.size; i++) {
        for (struct js_string *atom = atoms.lists[i], *next; atom; atom = next) {
            next = atom->next;
            atom->next = lists[atom->hash & (size - 1)];
            lists[atom->hash & (size - 1)] = atom;
        }
    }
    js_memory_free(atoms.lists, atoms.size * sizeof(*lists));
    atoms.lists = lists;
    atoms.size = size;
}

static struct js_string *find_atom(const void *data, size_t length, bool is_wide, uint32_t hash)
{
    if (atoms.size == 0)
        return NULL;
    for (struct js_string *atom = atoms.lists[hash & (atoms.size - 1)]; atom; atom = atom->next) {
        if (atom->hash == hash && atom->length == length && atom->is_wide == is_wide &&
            memcmp(atom->bytes, data, length << is_wide) == 0)
            return atom;
    }
    return NULL;
}

static struct js_string *add_atom(struct js_string *string, uint32_t hash)
{
    if (atoms.count >= atoms.size)
        grow_atoms();
    struct js_string **list = &atoms.lists[hash & (atoms.size - 1)];
    string->is_atom = true;
    string->hash = hash;
    string->index = find_index(string);
    string->next = *list;
    *list = string;
    atoms.count++;
    return string;
}

struct js_string *js_atom_from(struct js_string *string)
{
    if (string->is_atom)
        return string;
    js_string_whole(string);
    uint32_t hash = hash_bytes(string->bytes, (size_t)string->length << string->is_wide);
    struct js_string *atom = find_atom(string->bytes, string->length, string->is_wide, hash);
    return atom ? atom : add_atom(string, hash);
}

struct js_string *js_private_atom(struct js_string *string)
{
    js_string_whole(string);
    size_t size = (size_t)string->length << string->is_wide;
    /* With another hash, it is never taken for the usual atom with the same text. */
    uint32_t hash = ~hash_bytes(string->bytes, size);
    struct js_string *atom = find_atom(string->bytes, string->length, string->is_wide, hash);
    if (atom)
        return atom;
    atom = js_string_new(string->length, string->is_wide);
    memcpy(atom->bytes, string->bytes, size);
    atom->is_private = true;
    return add_atom(atom, hash);
}

struct js_string *js_atom(const char *text, size_t length)
{
    for (size_t i = 0; i < length; i++) {
        if ((uint8_t)text[i] >= 0x80)
            return js_atom_from(js_string_from(text, length));
    }
    uint32_t hash = hash_bytes(text, length);
    struct js_string *atom = find_atom(text, length, false, hash);
    return atom ? atom : add_atom(js_string_from(text, length), hash);
}

struct js_string *js_word_atom(const char *text)
{
    return js_atom(text, strlen(text));
}

struct js_string *js_atom_from_index(uint32_t index)
{
    char text[16];
    return js_atom(text, (size_t)snprintf(text, sizeof(text), "%u", index));
}

void js_strings_forget(void)
{
    if (!js.is_open) {
        atoms.lists = NULL; /* the memory is gone with everything else */
        atoms.count = atoms.size = 0;
        return;
    }
    for (uint32_t i = 0; i < atoms.size; i++) {
        for (struct js_string **link = &atoms.lists[i]; *link;) {
            if ((*link)->cell.is_marked) {
                link = &(*link)->next;
                continue;
            }
            *link = (*link)->next;
            atoms.count--;
        }
    }
}

/* --- Characters ---------------------------------------------------------------------- */

uint32_t js_character(const struct js_string *string, size_t index, size_t *length)
{
    uint32_t c = js_unit(string, index);
    *length = 1;
    if (c < 0xD800 || c >= 0xDC00 || index + 1 >= string->length)
        return c;
    uint32_t next = js_unit(string, index + 1);
    if (next < 0xDC00 || next >= 0xE000)
        return c;
    *length = 2;
    return 0x10000 + ((c - 0xD800) << 10) + (next - 0xDC00);
}

const char *js_find_letter(const char *letters, uint32_t character)
{
    for (; *letters; letters++) {
        if ((uint8_t)*letters == character)
            return letters;
    }
    return NULL;
}

bool js_is_space(uint32_t c)
{
    return c == ' ' || (c >= '\t' && c <= '\r') || c == 0xA0 || c == 0xFEFF || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F ||
           c == 0x205F || c == 0x3000;
}

/* All characters but those of ASCII and the blanks are taken for letters. */
bool js_is_name_start(uint32_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '$' || c == '_' ||
           (c >= 0x80 && !js_is_space(c));
}

bool js_is_name_part(uint32_t c)
{
    return js_is_name_start(c) || (c >= '0' && c <= '9');
}

/* Latin, Greek and Cyrillic letters. */
uint32_t js_lower(uint32_t c)
{
    if (c < 0x80)
        return c >= 'A' && c <= 'Z' ? c + 32 : c;
    if ((c >= 0xC0 && c <= 0xDE && c != 0xD7) || (c >= 0x391 && c <= 0x3A9) ||
        (c >= 0x410 && c <= 0x42F))
        return c + 32;
    if (c >= 0x400 && c <= 0x40F)
        return c + 80;
    if (c == 0x178)
        return 0xFF;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E))
        return c + (c & 1);
    if ((c >= 0x100 && c <= 0x177 && c != 0x130 && c != 0x131) || (c >= 0x460 && c <= 0x481) ||
        (c >= 0x48A && c <= 0x4BF) || (c >= 0x1E00 && c <= 0x1E95) || (c >= 0x1EA0 && c <= 0x1EFF))
        return c | 1;
    static const uint16_t pairs[][2] = {
        { 0x386, 0x3AC }, { 0x388, 0x3AD }, { 0x389, 0x3AE }, { 0x38A, 0x3AF }, { 0x38C, 0x3CC },
        { 0x38E, 0x3CD }, { 0x38F, 0x3CE }, { 0x1E9E, 0xDF },
    };
    for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
        if (pairs[i][0] == c)
            return pairs[i][1];
    }
    return c;
}

uint32_t js_upper(uint32_t c)
{
    if (c < 0x80)
        return c >= 'a' && c <= 'z' ? c - 32 : c;
    if (c == 0xB5)
        return 0x39C;
    if (c == 0xFF)
        return 0x178;
    if (c == 0x3C2)
        return 0x3A3;
    /* The one that becomes this when it is changed the other way round. */
    static const int16_t distances[] = { 32, 80, 1, 38, 37, 64, 63 };
    for (size_t i = 0; i < sizeof(distances) / sizeof(distances[0]); i++) {
        uint32_t upper = c - (uint32_t)distances[i];
        if (upper >= 0x80 && upper != c && js_lower(upper) == c)
            return upper;
    }
    return c;
}

/* --- Putting texts together ------------------------------------------------------------ */

static void make_room(struct js_builder *builder, size_t length)
{
    if (builder->length + length <= builder->room)
        return;
    if (builder->length + length > MAX_LENGTH) {
        js_builder_free(builder);
        js_throw(JS_RANGE_ERROR, "the text is too long");
    }
    size_t room = builder->room ? 2 * builder->room : 64;
    while (room < builder->length + length)
        room *= 2;
    if (builder->units)
        builder->units = js_memory_resize(builder->units, builder->room * sizeof(uint16_t),
                                          room * sizeof(uint16_t));
    else
        builder->bytes = js_memory_resize(builder->bytes, builder->room, room);
    builder->room = room;
}

static void make_wide(struct js_builder *builder)
{
    if (builder->units)
        return;
    make_room(builder, 1);
    builder->units = js_memory_get(builder->room * sizeof(uint16_t));
    for (size_t i = 0; i < builder->length; i++)
        builder->units[i] = (uint8_t)builder->bytes[i];
    js_memory_free(builder->bytes, builder->room);
    builder->bytes = NULL;
}

void js_put_unit(struct js_builder *builder, uint16_t unit)
{
    if (unit >= 0x80)
        make_wide(builder);
    if (builder->length == builder->room)
        make_room(builder, 1);
    if (builder->units)
        builder->units[builder->length++] = unit;
    else
        builder->bytes[builder->length++] = (char)unit;
}

void js_put_character(struct js_builder *builder, uint32_t c)
{
    if (c >= 0x10000) {
        js_put_unit(builder, (uint16_t)(0xD800 + ((c - 0x10000) >> 10)));
        c = 0xDC00 + (c & 0x3FF);
    }
    js_put_unit(builder, (uint16_t)c);
}

void js_put_text(struct js_builder *builder, const char *text)
{
    while (*text)
        js_put_unit(builder, (uint8_t)*text++);
}

void js_put_part(struct js_builder *builder, struct js_string *string, size_t start, size_t length)
{
    js_string_whole(string);
    if (string->is_wide)
        make_wide(builder);
    make_room(builder, length);
    if (!builder->units)
        memcpy(builder->bytes + builder->length, string->bytes + start, length);
    for (size_t i = 0; i < length && builder->units; i++)
        builder->units[builder->length + i] = js_unit(string, start + i);
    builder->length += length;
}

void js_put_string(struct js_builder *builder, struct js_string *string)
{
    js_put_part(builder, string, 0, string->length);
}

void js_builder_free(struct js_builder *builder)
{
    if (builder->units)
        js_memory_free(builder->units, builder->room * sizeof(uint16_t));
    else
        js_memory_free(builder->bytes, builder->room);
    *builder = (struct js_builder){ 0 };
}

struct js_string *js_builder_finish(struct js_builder *builder)
{
    struct js_string *string;
    if (builder->length == 0) {
        string = js.names.empty;
    } else if (builder->units) {
        string = js_string_from_units(builder->units, builder->length);
    } else {
        string = js_string_new(builder->length, false);
        memcpy(string->bytes, builder->bytes, builder->length);
    }
    js_builder_free(builder);
    return string;
}

/* --- For the host ------------------------------------------------------------------------ */

js_value js_text(const char *text, size_t length)
{
    return js_from_string(js_string_from(text, length));
}

js_value js_word(const char *text)
{
    return js_text(text, strlen(text));
}

const char *js_to_text(js_value value, size_t *length)
{
    struct js_string *string = js_string_whole(js_to_string(value));
    if (!string->is_wide) {
        *length = string->length;
        return string->bytes;
    }
    size_t size = 0;
    for (size_t i = 0, count; i < string->length; i += count) {
        uint32_t c = js_character(string, i, &count);
        size += c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
    }
    /* This is no right string, but the memory is freed like that of one. */
    char *text = js_string_new(size, false)->bytes, *at = text;
    for (size_t i = 0, count; i < string->length; i += count) {
        uint32_t c = js_character(string, i, &count);
        if (c >= 0xD800 && c < 0xE000)
            c = REPLACEMENT_CHARACTER;
        int more = c < 0x80 ? 0 : c < 0x800 ? 1 : c < 0x10000 ? 2 : 3;
        static const uint8_t starts[] = { 0, 0xC0, 0xE0, 0xF0 };
        *at++ = (char)(starts[more] | c >> (6 * more));
        while (more-- > 0)
            *at++ = (char)(0x80 | (c >> (6 * more) & 0x3F));
    }
    *length = size;
    return text;
}
