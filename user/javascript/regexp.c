#include "syntax.h"

/*
 * Regular expressions. The text of one becomes a tree, and that becomes instructions for a small
 * machine. Where there are several ways to go on, it takes the first one and remembers the others.
 * If it gets stuck, it goes back to the last of them.
 */

#define MAX_PROGRAM 200000
#define MAX_GROUPS  1000
#define MAX_WAYS    (1u << 22)
#define NO_MAXIMUM  0x7FFFFFFF

enum step_type {
    STEP_CHARACTER,
    STEP_ANY,
    STEP_SET,
    STEP_REPEAT,       /* the next step, which is for one character: from `a` to `b` times */
    STEP_JUMP,         /* to a */
    STEP_SPLIT,        /* go on with the next step, or else with a */
    STEP_SPLIT_LAST,   /* the other way round */
    STEP_GROUP_START,  /* `a` is the group. When going backwards, this comes last. */
    STEP_GROUP_END,
    STEP_FORGET,       /* the groups from a to b */
    STEP_REMEMBER,     /* the position, as number a */
    STEP_CHECK_MOVED,  /* fail if the position is still the same */
    STEP_REFERENCE,    /* the same text as group a */
    STEP_LINE_START,
    STEP_LINE_END,
    STEP_WORD_EDGE,    /* or not, with is_negated */
    STEP_LOOK,         /* whether the steps up to a fit here, or not */
    STEP_DONE,
};

struct step {
    uint8_t type;
    bool is_backward, is_lazy, is_negated;
    uint32_t a, b;
};

struct range {
    uint32_t first, last;
};

struct set {
    struct range *ranges;
    uint32_t count, room;
    bool is_negated;
    uint32_t ascii[4]; /* a bit for each of the first 128 characters, with everything included */
};

struct js_program {
    struct step *steps;
    uint32_t count, room;
    struct set *sets;
    uint32_t set_count, set_room;
    struct js_string **names; /* of the groups, or NULL */
    uint32_t name_room;
    int groups, positions;
    bool is_global, ignores_case, is_multiline, has_all, is_unicode, is_sticky, has_indices;
};

/* --- The tree ---------------------------------------------------------------------------- */

enum node_type {
    NODE_EMPTY, NODE_CHARACTER, NODE_ANY, NODE_SET, NODE_LIST, NODE_CHOICE, NODE_GROUP,
    NODE_REPEAT, NODE_REFERENCE, NODE_LINE_START, NODE_LINE_END, NODE_WORD_EDGE, NODE_LOOK,
};

struct node {
    enum node_type type;
    struct node *next;          /* in a list or choice */
    struct node *inside;
    uint32_t value;             /* character, set or group. A group without a number has 0. */
    struct js_string *name;     /* of a reference */
    uint32_t minimum, maximum;
    int first_group, last_group; /* inside of it */
    bool is_lazy, is_negated, is_backward;
};

struct reader {
    struct tree tree;
    struct js_program *program;
    const struct js_string *source;
    size_t at;
    int group_count;
    bool has_names;
};

static _Noreturn void fail(const char *message)
{
    js_throw(JS_SYNTAX_ERROR, "the regular expression is not valid: %s", message);
}

static bool is_end(const struct reader *reader)
{
    return reader->at >= reader->source->length;
}

static uint32_t peek(const struct reader *reader)
{
    return is_end(reader) ? 0xFFFFFFFF : js_unit(reader->source, reader->at);
}

static bool skip(struct reader *reader, char c)
{
    if (peek(reader) != (uint8_t)c)
        return false;
    reader->at++;
    return true;
}

static uint32_t read_character(struct reader *reader)
{
    size_t length = 1;
    uint32_t c = reader->program->is_unicode
                     ? js_character(reader->source, reader->at, &length)
                     : js_unit(reader->source, reader->at);
    reader->at += length;
    return c;
}

static struct node *new_node(struct reader *reader, enum node_type type)
{
    struct node *node = tree_get(&reader->tree, sizeof(*node));
    node->type = type;
    return node;
}

/* --- Sets of characters -------------------------------------------------------------------- */

static uint32_t new_set(struct js_program *program)
{
    if (program->set_count == program->set_room) {
        uint32_t room = program->set_room ? 2 * program->set_room : 4;
        program->sets = js_memory_resize(program->sets, program->set_room * sizeof(struct set),
                                         room * sizeof(struct set));
        program->set_room = room;
    }
    program->sets[program->set_count] = (struct set){ 0 };
    return program->set_count++;
}

static void add_range(struct set *set, uint32_t first, uint32_t last)
{
    if (set->count == set->room) {
        uint32_t room = set->room ? 2 * set->room : 4;
        set->ranges = js_memory_resize(set->ranges, set->room * sizeof(struct range),
                                       room * sizeof(struct range));
        set->room = room;
    }
    set->ranges[set->count++] = (struct range){ first, last };
}

static const struct range digits[] = { { '0', '9' } };
static const struct range word_characters[] = { { '0', '9' }, { 'A', 'Z' }, { '_', '_' },
                                                { 'a', 'z' } };
static const struct range spaces[] = {
    { 9, 13 }, { ' ', ' ' }, { 0xA0, 0xA0 }, { 0x1680, 0x1680 }, { 0x2000, 0x200A },
    { 0x2028, 0x2029 }, { 0x202F, 0x202F }, { 0x205F, 0x205F }, { 0x3000, 0x3000 },
    { 0xFEFF, 0xFEFF },
};

/* Add a list of ranges, which are in order, or everything else. */
static void add_ranges(struct set *set, const struct range *ranges, size_t count, bool is_negated)
{
    uint32_t start = 0;
    for (size_t i = 0; i < count; i++) {
        if (!is_negated)
            add_range(set, ranges[i].first, ranges[i].last);
        else if (ranges[i].first > start)
            add_range(set, start, ranges[i].first - 1);
        start = ranges[i].last + 1;
    }
    if (is_negated)
        add_range(set, start, 0x10FFFF);
}

#define ADD_RANGES(set, ranges, is_negated)                                                      \
    add_ranges(set, ranges, sizeof(ranges) / sizeof((ranges)[0]), is_negated)

/* \d, \w and \s, and their opposites. */
static bool add_class(struct set *set, uint32_t letter)
{
    switch (letter) {
    case 'd':
    case 'D':
        ADD_RANGES(set, digits, letter == 'D');
        return true;
    case 'w':
    case 'W':
        ADD_RANGES(set, word_characters, letter == 'W');
        return true;
    case 's':
    case 'S':
        ADD_RANGES(set, spaces, letter == 'S');
        return true;
    default:
        return false;
    }
}

static const struct range punctuation[] = {
    { '!', '#' }, { '%', '*' }, { ',', '/' }, { ':', ';' }, { '?', '@' }, { '[', ']' },
    { '_', '_' }, { '{', '{' }, { '}', '}' }, { 0xA1, 0xA1 }, { 0xA7, 0xA7 }, { 0xAB, 0xAB },
    { 0xB6, 0xB7 }, { 0xBB, 0xBB }, { 0xBF, 0xBF }, { 0x2010, 0x2027 }, { 0x2030, 0x205E },
    { 0x3001, 0x3003 }, { 0x3008, 0x3011 }, { 0xFF01, 0xFF0F },
};
static const struct range symbols[] = {
    { '$', '$' }, { '+', '+' }, { '<', '>' }, { '^', '^' }, { '`', '`' }, { '|', '|' },
    { '~', '~' }, { 0xA2, 0xA6 }, { 0xA8, 0xA9 }, { 0xAC, 0xAC }, { 0xAE, 0xB1 }, { 0xB4, 0xB4 },
    { 0xD7, 0xD7 }, { 0xF7, 0xF7 }, { 0x20A0, 0x20C0 }, { 0x2100, 0x214F }, { 0x2190, 0x23FF },
    { 0x2500, 0x2767 }, { 0x2794, 0x27BF }, { 0x2900, 0x2BFF }, { 0x1F000, 0x1FAFF },
};
static const struct range emoji[] = {
    { 0xA9, 0xA9 }, { 0xAE, 0xAE }, { 0x203C, 0x203C }, { 0x2049, 0x2049 }, { 0x2122, 0x2122 },
    { 0x2139, 0x2139 }, { 0x2194, 0x21AA }, { 0x231A, 0x23FF }, { 0x25AA, 0x25FE },
    { 0x2600, 0x27BF }, { 0x2934, 0x2935 }, { 0x2B05, 0x2B55 }, { 0x3030, 0x303D },
    { 0x1F000, 0x1FAFF },
};
static const struct range latin[] = { { 'A', 'Z' }, { 'a', 'z' }, { 0xC0, 0xD6 }, { 0xD8, 0xF6 },
                                      { 0xF8, 0x2B8 }, { 0x1E00, 0x1EFF } };
static const struct range greek[] = { { 0x370, 0x3FF }, { 0x1F00, 0x1FFF } };
static const struct range cyrillic[] = { { 0x400, 0x52F }, { 0x1C80, 0x1C88 } };
static const struct range han[] = { { 0x2E80, 0x2FD5 }, { 0x3005, 0x3007 }, { 0x3400, 0x4DBF },
                                    { 0x4E00, 0x9FFF }, { 0xF900, 0xFAFF }, { 0x20000, 0x323AF } };
static const struct range hiragana[] = { { 0x3041, 0x309F } };
static const struct range katakana[] = { { 0x30A0, 0x30FF }, { 0xFF66, 0xFF9D } };

/* Whether a character belongs to one of the groups of letters that are found by calculating. */
static bool is_letter(uint32_t c, char type)
{
    bool is_any = js_is_name_start(c) && c != '$' && c != '_';
    return type == 'L' ? is_any
         : type == 'c' ? is_any || c == '_' || (c >= '0' && c <= '9')
                       : is_any && (type == 'u' ? js_lower(c) != c : js_upper(c) != c);
}

/* \p{...}. Only what is used often is known, and not in every detail. */
static void add_property(struct reader *reader, struct set *set, bool is_negated)
{
    static const struct {
        const char *name;
        const struct range *ranges;
        size_t count;
        char letters;
    } known[] = {
#define RANGES(name, ranges) { name, ranges, sizeof(ranges) / sizeof((ranges)[0]), 0 }
        { "L", NULL, 0, 'L' }, { "Letter", NULL, 0, 'L' }, { "Alphabetic", NULL, 0, 'L' },
        { "Lu", NULL, 0, 'u' }, { "Uppercase", NULL, 0, 'u' }, { "Ll", NULL, 0, 'l' },
        { "Lowercase", NULL, 0, 'l' }, { "ID_Start", NULL, 0, 'L' }, { "XID_Start", NULL, 0, 'L' },
        { "ID_Continue", NULL, 0, 'c' }, { "XID_Continue", NULL, 0, 'c' },
        RANGES("N", digits), RANGES("Nd", digits), RANGES("Number", digits),
        RANGES("P", punctuation), RANGES("Punctuation", punctuation),
        RANGES("S", symbols), RANGES("Symbol", symbols), RANGES("Z", spaces), RANGES("Zs", spaces),
        RANGES("White_Space", spaces), RANGES("Emoji", emoji),
        RANGES("Emoji_Presentation", emoji), RANGES("Extended_Pictographic", emoji),
        RANGES("Latin", latin), RANGES("Greek", greek), RANGES("Cyrillic", cyrillic),
        RANGES("Han", han), RANGES("Hiragana", hiragana), RANGES("Katakana", katakana),
#undef RANGES
    };
    char name[32];
    size_t length = 0;
    if (!skip(reader, '{'))
        fail("{ is missing after \\p");
    while (!is_end(reader) && peek(reader) != '}' && length + 1 < sizeof(name)) {
        char c = (char)read_character(reader);
        if (c == '=') /* such as Script=Latin */
            length = 0;
        else
            name[length++] = c;
    }
    name[length] = '\0';
    if (!skip(reader, '}'))
        fail("} is missing after \\p");
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
        if (strcmp(known[i].name, name) != 0)
            continue;
        if (!known[i].letters) {
            add_ranges(set, known[i].ranges, known[i].count, is_negated);
            return;
        }
        uint32_t start = 0;
        for (uint32_t c = 1; c <= 0x30000; c++) {
            bool is_end_of_range = c == 0x30000 || is_letter(c, known[i].letters) !=
                                                       is_letter(c - 1, known[i].letters);
            if (!is_end_of_range)
                continue;
            if (is_letter(c - 1, known[i].letters) != is_negated)
                add_range(set, start, c == 0x30000 && is_negated ? 0x10FFFF : c - 1);
            start = c;
        }
        return;
    }
    fail("this kind of \\p is not supported");
}

static bool in_ranges(const struct set *set, uint32_t c)
{
    for (uint32_t i = 0; i < set->count; i++) {
        if (c >= set->ranges[i].first && c <= set->ranges[i].last)
            return true;
    }
    return false;
}

static bool in_set(const struct set *set, uint32_t c, bool ignores_case)
{
    return (in_ranges(set, c) || (ignores_case && (in_ranges(set, js_lower(c)) ||
                                                   in_ranges(set, js_upper(c))))) !=
           set->is_negated;
}

static void finish_set(struct js_program *program, struct set *set)
{
    for (uint32_t c = 0; c < 128; c++) {
        if (in_set(set, c, program->ignores_case))
            set->ascii[c / 32] |= 1u << c % 32;
    }
}

/* --- Reading ---------------------------------------------------------------------------------- */

static uint32_t read_hex(struct reader *reader, int digit_count)
{
    size_t start = reader->at;
    uint32_t value = 0;
    for (int i = 0; i < digit_count; i++) {
        uint32_t c = peek(reader);
        int digit = c >= '0' && c <= '9' ? (int)(c - '0')
                  : (c | 32) >= 'a' && (c | 32) <= 'f' ? (int)((c | 32) - 'a' + 10) : -1;
        if (digit < 0) {
            reader->at = start;
            return 0xFFFFFFFF;
        }
        value = 16 * value + (uint32_t)digit;
        reader->at++;
    }
    return value;
}

/* What follows a \ and means a single character. */
static uint32_t read_escape(struct reader *reader)
{
    uint32_t c = read_character(reader), value;
    switch (c) {
    case 'n':
        return '\n';
    case 'r':
        return '\r';
    case 't':
        return '\t';
    case 'v':
        return '\v';
    case 'f':
        return '\f';
    case '0':
        return 0;
    case 'c':
        value = peek(reader);
        if ((value | 32) < 'a' || (value | 32) > 'z')
            return 'c';
        reader->at++;
        return value & 31;
    case 'x':
        value = read_hex(reader, 2);
        return value == 0xFFFFFFFF ? 'x' : value;
    case 'u':
        if (reader->program->is_unicode && skip(reader, '{')) {
            value = 0;
            while (!skip(reader, '}')) {
                uint32_t digit = read_hex(reader, 1);
                if (digit == 0xFFFFFFFF || value > 0x10FFFF)
                    fail("\\u{...} is no character");
                value = 16 * value + digit;
            }
            return value;
        }
        value = read_hex(reader, 4);
        if (value == 0xFFFFFFFF)
            return 'u';
        if (reader->program->is_unicode && value >= 0xD800 && value < 0xDC00 &&
            peek(reader) == '\\') { /* two halves of one character */
            size_t start = reader->at++;
            uint32_t low = skip(reader, 'u') ? read_hex(reader, 4) : 0;
            if (low >= 0xDC00 && low < 0xE000)
                return 0x10000 + ((value - 0xD800) << 10) + (low - 0xDC00);
            reader->at = start;
        }
        return value;
    default:
        return c;
    }
}

/* One character of [...], or 0xFFFFFFFF if it was a whole class, which has been added. */
static uint32_t read_set_character(struct reader *reader, struct set *set)
{
    if (is_end(reader))
        fail("] is missing");
    if (!skip(reader, '\\'))
        return read_character(reader);
    uint32_t c = peek(reader);
    if (c == 0xFFFFFFFF)
        fail("it ends with \\");
    if (add_class(set, c)) {
        reader->at++;
        return 0xFFFFFFFF;
    }
    if ((c == 'p' || c == 'P') && reader->program->is_unicode) {
        reader->at++;
        add_property(reader, set, c == 'P');
        return 0xFFFFFFFF;
    }
    if (c == 'b') {
        reader->at++;
        return '\b';
    }
    return read_escape(reader);
}

static struct node *read_set(struct reader *reader)
{
    struct node *node = new_node(reader, NODE_SET);
    node->value = new_set(reader->program);
    struct set *set = &reader->program->sets[node->value];
    set->is_negated = skip(reader, '^');
    while (!skip(reader, ']')) {
        uint32_t first = read_set_character(reader, set);
        if (peek(reader) == '-' && reader->at + 1 < reader->source->length &&
            js_unit(reader->source, reader->at + 1) != ']') {
            reader->at++;
            uint32_t last = read_set_character(reader, set);
            if (first != 0xFFFFFFFF && last != 0xFFFFFFFF) {
                if (last < first)
                    fail("a range in [...] is in the wrong order");
                add_range(set, first, last);
                continue;
            }
            add_range(set, '-', '-');
            if (last != 0xFFFFFFFF)
                add_range(set, last, last);
        }
        if (first != 0xFFFFFFFF)
            add_range(set, first, first);
    }
    finish_set(reader->program, set);
    return node;
}

static struct node *class_node(struct reader *reader, uint32_t letter)
{
    struct node *node = new_node(reader, NODE_SET);
    node->value = new_set(reader->program);
    struct set *set = &reader->program->sets[node->value];
    if (letter == 'p' || letter == 'P')
        add_property(reader, set, letter == 'P');
    else
        add_class(set, letter);
    finish_set(reader->program, set);
    return node;
}

/* A number, or NO_MAXIMUM if it is not there. */
static uint32_t read_number(struct reader *reader)
{
    uint32_t number = 0;
    if (peek(reader) < '0' || peek(reader) > '9')
        return NO_MAXIMUM;
    while (peek(reader) >= '0' && peek(reader) <= '9') {
        number = 10 * number + peek(reader) - '0';
        if (number > 100000000)
            number = 100000000;
        reader->at++;
    }
    return number;
}

static struct js_string *read_group_name(struct reader *reader)
{
    size_t start = reader->at;
    while (!is_end(reader) && peek(reader) != '>')
        reader->at++;
    if (is_end(reader) || reader->at == start)
        fail("the name of a group is not valid");
    struct js_string *name = js_string_part((struct js_string *)reader->source, start,
                                            reader->at - start);
    reader->at++;
    return js_atom_from(name);
}

static struct node *read_choice(struct reader *reader);

static void name_group(struct js_program *program, int group, struct js_string *name)
{
    if ((uint32_t)group >= program->name_room) {
        uint32_t room = (uint32_t)group + 8;
        program->names = js_memory_resize(program->names, program->name_room * sizeof(name),
                                          room * sizeof(name));
        memset(program->names + program->name_room, 0,
               (room - program->name_room) * sizeof(name));
        program->name_room = room;
    }
    program->names[group] = name;
}

/* What follows a ( */
static struct node *read_group(struct reader *reader)
{
    struct node *node = new_node(reader, NODE_GROUP);
    if (skip(reader, '?')) {
        if (skip(reader, '<') && peek(reader) != '=' && peek(reader) != '!') {
            node->value = (uint32_t)reader->group_count;
            name_group(reader->program, reader->group_count++, read_group_name(reader));
        } else if (!skip(reader, ':')) {
            node->type = NODE_LOOK;
            node->is_backward = js_unit(reader->source, reader->at - 1) == '<';
            node->is_negated = skip(reader, '!');
            if (!node->is_negated && !skip(reader, '='))
                fail("this kind of group is not known");
        }
    } else {
        node->value = (uint32_t)reader->group_count++;
    }
    if (reader->group_count > MAX_GROUPS)
        fail("there are too many groups");
    node->first_group = reader->group_count;
    node->inside = read_choice(reader);
    node->last_group = reader->group_count;
    if (!skip(reader, ')'))
        fail(") is missing");
    return node;
}

static struct node *read_backslash(struct reader *reader)
{
    struct node *node;
    uint32_t c = peek(reader);
    switch (c) {
    case 0xFFFFFFFF:
        fail("it ends with \\");
    case 'b':
    case 'B':
        reader->at++;
        node = new_node(reader, NODE_WORD_EDGE);
        node->is_negated = c == 'B';
        return node;
    case 'd': case 'D': case 'w': case 'W': case 's': case 'S':
        reader->at++;
        return class_node(reader, c);
    case 'p':
    case 'P':
        if (!reader->program->is_unicode)
            break;
        reader->at++;
        return class_node(reader, c);
    case 'k':
        if (!reader->has_names)
            break;
        reader->at++;
        if (!skip(reader, '<'))
            fail("\\k needs a name");
        node = new_node(reader, NODE_REFERENCE);
        node->name = read_group_name(reader);
        return node;
    default:
        if (c >= '1' && c <= '9') {
            size_t start = reader->at;
            uint32_t number = read_number(reader);
            /* Whether there are so many groups is only known at the end. */
            size_t groups = 0;
            bool is_in_set = false;
            for (size_t i = 0; i + 1 < reader->source->length; i++) {
                uint32_t unit = js_unit(reader->source, i);
                if (unit == '\\')
                    i++;
                else if (is_in_set || unit == '[')
                    is_in_set = unit != ']';
                else if (unit == '(' && js_unit(reader->source, i + 1) != '?')
                    groups++;
                else if (unit == '(' && i + 3 < reader->source->length &&
                         js_unit(reader->source, i + 2) == '<' &&
                         js_unit(reader->source, i + 3) != '=' &&
                         js_unit(reader->source, i + 3) != '!')
                    groups++;
            }
            if (number <= groups) {
                node = new_node(reader, NODE_REFERENCE);
                node->value = number;
                return node;
            }
            reader->at = start;
            if (c < '8') { /* an old way to write a character, with base 8 */
                number = 0;
                for (int i = 0; i < 3 && peek(reader) >= '0' && peek(reader) <= '7' &&
                                8 * number + peek(reader) - '0' < 256; i++)
                    number = 8 * number + (uint32_t)read_character(reader) - '0';
                node = new_node(reader, NODE_CHARACTER);
                node->value = number;
                return node;
            }
        }
        break;
    }
    node = new_node(reader, NODE_CHARACTER);
    node->value = read_escape(reader);
    return node;
}

/* Something that can be repeated. */
static struct node *read_part(struct reader *reader)
{
    struct node *node;
    uint32_t c = read_character(reader);
    switch (c) {
    case '^':
        return new_node(reader, NODE_LINE_START);
    case '$':
        return new_node(reader, NODE_LINE_END);
    case '.':
        return new_node(reader, NODE_ANY);
    case '[':
        return read_set(reader);
    case '(':
        return read_group(reader);
    case '\\':
        return read_backslash(reader);
    case '*':
    case '+':
    case '?':
        fail("there is nothing to repeat");
    default:
        node = new_node(reader, NODE_CHARACTER);
        node->value = c;
        return node;
    }
}

static struct node *read_repeat(struct reader *reader, struct node *inside, int first_group)
{
    size_t start = reader->at;
    uint32_t minimum, maximum;
    if (skip(reader, '*')) {
        minimum = 0;
        maximum = NO_MAXIMUM;
    } else if (skip(reader, '+')) {
        minimum = 1;
        maximum = NO_MAXIMUM;
    } else if (skip(reader, '?')) {
        minimum = 0;
        maximum = 1;
    } else if (skip(reader, '{')) {
        minimum = maximum = read_number(reader);
        if (minimum != NO_MAXIMUM && skip(reader, ','))
            maximum = read_number(reader);
        if (minimum == NO_MAXIMUM || !skip(reader, '}')) { /* just a { */
            reader->at = start;
            return inside;
        }
        if (maximum < minimum)
            fail("the numbers in {...} are in the wrong order");
    } else {
        return inside;
    }
    struct node *node = new_node(reader, NODE_REPEAT);
    node->inside = inside;
    node->minimum = minimum;
    node->maximum = maximum;
    node->is_lazy = skip(reader, '?');
    node->first_group = first_group;
    node->last_group = reader->group_count;
    return node;
}

static struct node *read_list(struct reader *reader)
{
    struct node *list = new_node(reader, NODE_LIST), **end = &list->inside;
    while (!is_end(reader) && peek(reader) != '|' && peek(reader) != ')') {
        int first_group = reader->group_count;
        struct node *part = read_part(reader);
        *end = read_repeat(reader, part, first_group);
        end = &(*end)->next;
    }
    return list;
}

static struct node *read_choice(struct reader *reader)
{
    js_check_stack();
    struct node *first = read_list(reader);
    if (peek(reader) != '|')
        return first;
    struct node *choice = new_node(reader, NODE_CHOICE), **end = &first->next;
    choice->inside = first;
    while (skip(reader, '|')) {
        *end = read_list(reader);
        end = &(*end)->next;
    }
    return choice;
}

/* --- Writing the steps ------------------------------------------------------------------------ */

static uint32_t add_step(struct js_program *program, enum step_type type, uint32_t a, uint32_t b)
{
    if (program->count == MAX_PROGRAM)
        fail("it is too large");
    if (program->count == program->room) {
        uint32_t room = program->room ? 2 * program->room : 8;
        program->steps = js_memory_resize(program->steps, program->room * sizeof(struct step),
                                          room * sizeof(struct step));
        program->room = room;
    }
    program->steps[program->count] = (struct step){ .type = (uint8_t)type, .a = a, .b = b };
    return program->count++;
}

static bool is_single(const struct node *node)
{
    return node->type == NODE_CHARACTER || node->type == NODE_ANY || node->type == NODE_SET;
}

static void write_node(struct js_program *program, const struct node *node, bool is_backward);

/* When going backwards, the last part comes first. */
static void write_list(struct js_program *program, const struct node *part, bool is_backward)
{
    if (!is_backward) {
        for (; part; part = part->next)
            write_node(program, part, false);
    } else if (part) {
        js_check_stack();
        write_list(program, part->next, true);
        write_node(program, part, true);
    }
}

static void write_repeat(struct js_program *program, const struct node *node, bool is_backward)
{
    const struct node *inside = node->inside;
    if (is_single(inside)) {
        uint32_t step = add_step(program, STEP_REPEAT, node->minimum, node->maximum);
        program->steps[step].is_lazy = node->is_lazy;
        write_node(program, inside, is_backward);
        return;
    }
    enum step_type split = node->is_lazy ? STEP_SPLIT_LAST : STEP_SPLIT;
    bool has_groups = node->last_group > node->first_group;
    uint32_t groups[2] = { (uint32_t)node->first_group, (uint32_t)node->last_group };
    for (uint32_t i = 0; i < node->minimum; i++) {
        js_check_time();
        if (has_groups && i > 0)
            add_step(program, STEP_FORGET, groups[0], groups[1]);
        write_node(program, inside, is_backward);
    }
    if (node->maximum == NO_MAXIMUM) {
        uint32_t position = (uint32_t)program->positions++;
        uint32_t start = add_step(program, split, 0, 0);
        add_step(program, STEP_REMEMBER, position, 0);
        if (has_groups)
            add_step(program, STEP_FORGET, groups[0], groups[1]);
        write_node(program, inside, is_backward);
        add_step(program, STEP_CHECK_MOVED, position, 0);
        add_step(program, STEP_JUMP, start, 0);
        program->steps[start].a = program->count;
        return;
    }
    uint32_t last = NO_INDEX; /* a list of the splits, to set where they go */
    for (uint32_t i = node->minimum; i < node->maximum; i++) {
        last = add_step(program, split, last, 0);
        uint32_t position = (uint32_t)program->positions++;
        add_step(program, STEP_REMEMBER, position, 0);
        if (has_groups)
            add_step(program, STEP_FORGET, groups[0], groups[1]);
        write_node(program, inside, is_backward);
        add_step(program, STEP_CHECK_MOVED, position, 0);
    }
    while (last != NO_INDEX) {
        uint32_t before = program->steps[last].a;
        program->steps[last].a = program->count;
        last = before;
    }
}

static void write_node(struct js_program *program, const struct node *node, bool is_backward)
{
    uint32_t step;
    js_check_stack();
    switch (node->type) {
    case NODE_EMPTY:
        break;
    case NODE_CHARACTER:
        step = add_step(program, STEP_CHARACTER,
                        program->ignores_case ? js_upper(node->value) : node->value, 0);
        program->steps[step].is_backward = is_backward;
        break;
    case NODE_ANY:
        step = add_step(program, STEP_ANY, 0, 0);
        program->steps[step].is_backward = is_backward;
        break;
    case NODE_SET:
        step = add_step(program, STEP_SET, node->value, 0);
        program->steps[step].is_backward = is_backward;
        break;
    case NODE_LIST:
        write_list(program, node->inside, is_backward);
        break;
    case NODE_CHOICE: {
        uint32_t last = NO_INDEX;
        for (const struct node *part = node->inside; part; part = part->next) {
            if (!part->next) {
                write_node(program, part, is_backward);
                break;
            }
            uint32_t split = add_step(program, STEP_SPLIT, 0, 0);
            write_node(program, part, is_backward);
            last = add_step(program, STEP_JUMP, last, 0);
            program->steps[split].a = program->count;
        }
        while (last != NO_INDEX) {
            uint32_t before = program->steps[last].a;
            program->steps[last].a = program->count;
            last = before;
        }
        break;
    }
    case NODE_GROUP:
        if (node->value)
            add_step(program, is_backward ? STEP_GROUP_END : STEP_GROUP_START, node->value, 0);
        write_node(program, node->inside, is_backward);
        if (node->value)
            add_step(program, is_backward ? STEP_GROUP_START : STEP_GROUP_END, node->value, 0);
        break;
    case NODE_REPEAT:
        write_repeat(program, node, is_backward);
        break;
    case NODE_REFERENCE: {
        uint32_t group = node->value;
        for (uint32_t i = 1; node->name && i < program->name_room; i++) {
            if (program->names[i] == node->name)
                group = i;
        }
        if (group == 0)
            fail("there is no group with this name");
        step = add_step(program, STEP_REFERENCE, group, 0);
        program->steps[step].is_backward = is_backward;
        break;
    }
    case NODE_LINE_START:
        add_step(program, STEP_LINE_START, 0, 0);
        break;
    case NODE_LINE_END:
        add_step(program, STEP_LINE_END, 0, 0);
        break;
    case NODE_WORD_EDGE:
        step = add_step(program, STEP_WORD_EDGE, 0, 0);
        program->steps[step].is_negated = node->is_negated;
        break;
    case NODE_LOOK:
        step = add_step(program, STEP_LOOK, 0, 0);
        program->steps[step].is_negated = node->is_negated;
        write_node(program, node->inside, node->is_backward);
        add_step(program, STEP_DONE, 0, 0);
        program->steps[step].a = program->count;
        break;
    }
}

struct compilation {
    struct reader reader;
    struct js_string *flags;
};

static void compile(void *context)
{
    struct compilation *job = context;
    struct reader *reader = &job->reader;
    struct js_program *program = reader->program;
    for (uint32_t i = 0; i < job->flags->length; i++) {
        uint16_t flag = js_unit(job->flags, i);
        bool *field = flag == 'g' ? &program->is_global : flag == 'i' ? &program->ignores_case
                    : flag == 'm' ? &program->is_multiline : flag == 's' ? &program->has_all
                    : flag == 'u' || flag == 'v' ? &program->is_unicode
                    : flag == 'y' ? &program->is_sticky : flag == 'd' ? &program->has_indices
                                                                      : NULL;
        if (!field || *field)
            fail("its flags are not valid");
        *field = true;
    }
    for (size_t i = 0; i + 3 < reader->source->length; i++) {
        if (js_unit(reader->source, i) == '(' && js_unit(reader->source, i + 1) == '?' &&
            js_unit(reader->source, i + 2) == '<' && js_unit(reader->source, i + 3) != '=' &&
            js_unit(reader->source, i + 3) != '!')
            reader->has_names = true;
    }
    reader->group_count = 1;
    struct node *node = read_choice(reader);
    if (!is_end(reader))
        fail("there is a ) too many");
    program->groups = reader->group_count;
    write_node(program, node, false);
    add_step(program, STEP_DONE, 0, 0);
}

struct js_program *js_regexp_compile(struct js_string *source, struct js_string *flags)
{
    struct js_program *program = js_memory_get(sizeof(*program));
    *program = (struct js_program){ 0 };
    struct compilation job = {
        .reader = { .program = program, .source = js_string_whole(source) },
        .flags = js_string_whole(flags),
    };
    js_value error;
    bool is_fine = js_attempt(compile, &job, &error);
    tree_free(&job.reader.tree);
    if (!is_fine) {
        js_regexp_free(program);
        js_throw_value(error);
    }
    return program;
}

void js_regexp_free(struct js_program *program)
{
    if (!program)
        return;
    for (uint32_t i = 0; i < program->set_count; i++)
        js_memory_free(program->sets[i].ranges, program->sets[i].room * sizeof(struct range));
    js_memory_free(program->sets, program->set_room * sizeof(struct set));
    js_memory_free(program->steps, program->room * sizeof(struct step));
    js_memory_free(program->names, program->name_room * sizeof(program->names[0]));
    js_memory_free(program, sizeof(*program));
}

void js_regexp_mark(const struct js_program *program)
{
    for (uint32_t i = 0; program && i < program->name_room; i++)
        js_mark_cell(program->names[i]);
}

int js_regexp_groups(const struct js_program *program)
{
    return program->groups;
}

struct js_string *js_regexp_group_name(const struct js_program *program, int group)
{
    return (uint32_t)group < program->name_room ? program->names[group] : NULL;
}

bool js_regexp_has_flag(const struct js_program *program, char flag)
{
    return flag == 'g' ? program->is_global : flag == 'i' ? program->ignores_case
         : flag == 'm' ? program->is_multiline : flag == 's' ? program->has_all
         : flag == 'u' ? program->is_unicode : flag == 'd' ? program->has_indices
                                                           : program->is_sticky;
}

/* --- Matching --------------------------------------------------------------------------------- */

/* Another way to go on, or something that has to be undone before the ones below it are taken. */
struct way {
    uint32_t step;  /* or one of these */
#define WAY_GROUP    0xFFFFFFFF /* set `numbers[position]` to `other` */
#define WAY_END      0xFFFFFFFE /* there are no more in this part */
    int32_t position;
    int32_t other;  /* for a STEP_REPEAT that has been done: how far it can still go. Or: */
#define WAY_START (-1) /* the step has not been done yet */
};

struct matcher {
    const struct js_program *program;
    const struct js_string *text;
    int32_t length;
    int32_t *numbers; /* start and end of all groups, and then the positions */
    struct way *ways;
    uint32_t count, room;
};

static void add_way(struct matcher *matcher, uint32_t step, int32_t position, int32_t other)
{
    if (matcher->count == matcher->room) {
        uint32_t room = 2 * matcher->room;
        if (room > MAX_WAYS)
            js_throw(JS_RANGE_ERROR, "the regular expression is too complicated for this text");
        matcher->ways = js_memory_resize(matcher->ways, matcher->room * sizeof(struct way),
                                         room * sizeof(struct way));
        matcher->room = room;
    }
    matcher->ways[matcher->count++] = (struct way){ step, position, other };
}

static void set_number(struct matcher *matcher, uint32_t index, int32_t value)
{
    add_way(matcher, WAY_GROUP, (int32_t)index, matcher->numbers[index]);
    matcher->numbers[index] = value;
}

static bool is_line_end(uint32_t c)
{
    return c == '\n' || c == '\r' || c == 0x2028 || c == 0x2029;
}

static bool is_word(const struct matcher *matcher, int32_t position)
{
    if (position < 0 || position >= matcher->length)
        return false;
    uint32_t c = js_unit(matcher->text, (size_t)position);
    return (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') || c == '_';
}

/* Get the character at a position, or before it, and go past it. */
static bool take_character(const struct matcher *matcher, int32_t *position, bool is_backward,
                           uint32_t *character)
{
    if (is_backward ? *position <= 0 : *position >= matcher->length)
        return false;
    if (is_backward)
        --*position;
    *character = js_unit(matcher->text, (size_t)*position);
    if (matcher->program->is_unicode && *character >= 0xD800 && *character < 0xE000) {
        size_t length;
        if (is_backward) {
            if (*position > 0 && *character >= 0xDC00) {
                uint32_t whole = js_character(matcher->text, (size_t)*position - 1, &length);
                if (length == 2) {
                    *character = whole;
                    --*position;
                }
            }
            return true;
        }
        *character = js_character(matcher->text, (size_t)*position, &length);
        *position += (int32_t)length;
        return true;
    }
    if (!is_backward)
        ++*position;
    return true;
}

/* A step for one character. */
static bool fits(const struct matcher *matcher, const struct step *step, int32_t *position)
{
    uint32_t c;
    int32_t next = *position;
    if (!take_character(matcher, &next, step->is_backward, &c))
        return false;
    bool is_fitting;
    if (step->type == STEP_CHARACTER) {
        is_fitting = (matcher->program->ignores_case ? js_upper(c) : c) == step->a;
    } else if (step->type == STEP_ANY) {
        is_fitting = matcher->program->has_all || !is_line_end(c);
    } else {
        const struct set *set = &matcher->program->sets[step->a];
        is_fitting = c < 128 ? set->ascii[c / 32] >> c % 32 & 1
                             : in_set(set, c, matcher->program->ignores_case);
    }
    if (is_fitting)
        *position = next;
    return is_fitting;
}

static bool fits_reference(const struct matcher *matcher, const struct step *step,
                           int32_t *position)
{
    int32_t start = matcher->numbers[2 * step->a], end = matcher->numbers[2 * step->a + 1];
    int32_t length = end - start;
    if (start < 0 || end < 0)
        return true;
    int32_t from = step->is_backward ? *position - length : *position;
    if (from < 0 || from + length > matcher->length)
        return false;
    for (int32_t i = 0; i < length; i++) {
        uint32_t a = js_unit(matcher->text, (size_t)(start + i));
        uint32_t b = js_unit(matcher->text, (size_t)(from + i));
        if (a != b && !(matcher->program->ignores_case && js_upper(a) == js_upper(b)))
            return false;
    }
    *position = step->is_backward ? from : from + length;
    return true;
}

/* The position one character back from where a repeated step has come to. */
static int32_t step_back(const struct matcher *matcher, int32_t position, bool is_backward)
{
    uint32_t c;
    take_character(matcher, &position, !is_backward, &c);
    return position;
}

/* Do the steps from one on, up to STEP_DONE. */
static bool match(struct matcher *matcher, uint32_t at, int32_t position, int32_t *end)
{
    const struct js_program *program = matcher->program;
    uint32_t first = matcher->count;
    js_check_stack();
    add_way(matcher, WAY_END, 0, 0);
    for (;;) {
        const struct step *step = &program->steps[at];
        bool is_fine = true;
        switch ((enum step_type)step->type) {
        case STEP_CHARACTER:
        case STEP_ANY:
        case STEP_SET:
            is_fine = fits(matcher, step, &position);
            at++;
            break;
        case STEP_REPEAT: {
            uint32_t count = 0, wanted = step->is_lazy ? step->a : step->b;
            int32_t least = position;
            while (count < wanted && fits(matcher, step + 1, &position)) {
                if (++count <= step->a)
                    least = position;
                js_check_time();
            }
            is_fine = count >= step->a;
            /* The other ways are the same with one more or one less. */
            if (is_fine && step->is_lazy && step->b > count)
                add_way(matcher, at, position, (int32_t)(step->b - count));
            else if (is_fine && !step->is_lazy && position != least)
                add_way(matcher, at, position, least);
            at += 2;
            break;
        }
        case STEP_JUMP:
            at = step->a;
            js_check_time();
            break;
        case STEP_SPLIT:
            add_way(matcher, step->a, position, WAY_START);
            at++;
            break;
        case STEP_SPLIT_LAST:
            add_way(matcher, at + 1, position, WAY_START);
            at = step->a;
            break;
        case STEP_GROUP_START:
            set_number(matcher, 2 * step->a, position);
            at++;
            break;
        case STEP_GROUP_END:
            set_number(matcher, 2 * step->a + 1, position);
            at++;
            break;
        case STEP_FORGET:
            for (uint32_t i = 2 * step->a; i < 2 * step->b; i++) {
                if (matcher->numbers[i] >= 0)
                    set_number(matcher, i, -1);
            }
            at++;
            break;
        case STEP_REMEMBER:
            set_number(matcher, 2 * (uint32_t)program->groups + step->a, position);
            at++;
            break;
        case STEP_CHECK_MOVED:
            is_fine = matcher->numbers[2 * (uint32_t)program->groups + step->a] != position;
            at++;
            break;
        case STEP_REFERENCE:
            is_fine = fits_reference(matcher, step, &position);
            at++;
            break;
        case STEP_LINE_START:
            is_fine = position == 0 ||
                      (program->is_multiline &&
                       is_line_end(js_unit(matcher->text, (size_t)position - 1)));
            at++;
            break;
        case STEP_LINE_END:
            is_fine = position == matcher->length ||
                      (program->is_multiline &&
                       is_line_end(js_unit(matcher->text, (size_t)position)));
            at++;
            break;
        case STEP_WORD_EDGE:
            is_fine = (is_word(matcher, position - 1) != is_word(matcher, position)) !=
                      step->is_negated;
            at++;
            break;
        case STEP_LOOK: {
            int32_t ignored;
            uint32_t before = matcher->count;
            bool is_found = match(matcher, at + 1, position, &ignored);
            is_fine = is_found != step->is_negated;
            if (is_found) { /* keep what has to be undone, but there are no other ways in it */
                uint32_t kept = before;
                for (uint32_t i = before; i < matcher->count; i++) {
                    if (matcher->ways[i].step == WAY_GROUP)
                        matcher->ways[kept++] = matcher->ways[i];
                }
                matcher->count = kept;
            }
            at = step->a;
            break;
        }
        case STEP_DONE:
            *end = position;
            return true;
        }
        if (is_fine)
            continue;

        for (;;) { /* take the last other way */
            struct way *way = &matcher->ways[--matcher->count];
            js_check_time();
            if (way->step == WAY_GROUP) {
                matcher->numbers[way->position] = way->other;
                continue;
            }
            if (way->step == WAY_END) {
                matcher->count = first;
                return false;
            }
            const struct step *other = &program->steps[way->step];
            at = way->step;
            position = way->position;
            if (way->other == WAY_START)
                break;
            if (other->is_lazy) {
                if (!fits(matcher, other + 1, &position))
                    continue;
                if (--way->other > 0) {
                    way->position = position;
                    matcher->count++;
                }
            } else {
                position = step_back(matcher, position, other[1].is_backward);
                if (position != way->other) {
                    way->position = position;
                    matcher->count++;
                }
            }
            at += 2;
            break;
        }
    }
}

struct search {
    struct matcher matcher;
    size_t start;
    int32_t *numbers;
    bool is_found;
};

static void search(void *context)
{
    struct search *search = context;
    struct matcher *matcher = &search->matcher;
    const struct js_program *program = matcher->program;
    const struct step *first = &program->steps[0];
    bool is_simple = first->type == STEP_CHARACTER && !program->ignores_case && first->a < 0xD800;
    int count = 2 * program->groups + program->positions;
    for (int32_t start = (int32_t)search->start; start <= matcher->length; start++) {
        js_check_time();
        if (is_simple && !program->is_sticky &&
            (start == matcher->length || js_unit(matcher->text, (size_t)start) != first->a))
            continue;
        for (int i = 0; i < count; i++)
            matcher->numbers[i] = -1;
        matcher->count = 0;
        if (match(matcher, 0, start, &matcher->numbers[1])) {
            matcher->numbers[0] = start;
            search->is_found = true;
            return;
        }
        if (program->is_sticky)
            return;
    }
}

bool js_regexp_match(const struct js_program *program, struct js_string *text, size_t start,
                     int *groups)
{
    size_t size = (size_t)(2 * program->groups + program->positions) * sizeof(int32_t);
    js_string_whole(text);
    struct search job = {
        .matcher = { .program = program, .text = text, .length = (int32_t)text->length,
                     .room = 64 },
        .start = start,
    };
    if (start > text->length)
        return false;
    job.matcher.numbers = js_memory_get(size);
    job.matcher.ways = js_memory_get(job.matcher.room * sizeof(struct way));
    js_value error;
    bool is_fine = js_attempt(search, &job, &error);
    if (is_fine && job.is_found)
        memcpy(groups, job.matcher.numbers, (size_t)(2 * program->groups) * sizeof(int));
    js_memory_free(job.matcher.ways, job.matcher.room * sizeof(struct way));
    js_memory_free(job.matcher.numbers, size);
    if (!is_fine)
        js_throw_value(error);
    return job.is_found;
}
