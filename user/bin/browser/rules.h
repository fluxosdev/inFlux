#pragma once

#include "browser.h"

/* What css.c makes of style sheets, for style.c. */

/* One condition of a selector, such as .name or [name=value]. */
struct test {
    struct test *next;
    enum test_type {
        TEST_TAG, TEST_CLASS, TEST_ID,
        TEST_ATTRIBUTE,          /* it is there */
        TEST_IS, TEST_WORD, TEST_DASH, TEST_START, TEST_END, TEST_CONTAINS, /* its value */
        TEST_NTH, TEST_NTH_LAST, /* its position among its siblings... */
        TEST_NTH_TYPE, TEST_NTH_LAST_TYPE, /* ...or those with the same name */
        TEST_ROOT, TEST_SCOPE, TEST_EMPTY, TEST_LINK, TEST_CHECKED, TEST_TEXT_ONLY,
        TEST_DISABLED, TEST_ENABLED,
        TEST_NOT, TEST_ANY,      /* of the selectors in `list` */
        TEST_ALWAYS, TEST_NEVER,
    } type;
    const struct atom *name;
    struct text value;
    bool ignores_case;
    int step, offset; /* for positions: step * n + offset */
    const struct selector *list;
};

/* Conditions for one element, and which other one has to be where. */
struct compound {
    const struct test *tests;
    enum relation { RELATION_NONE, RELATION_IN, RELATION_CHILD, RELATION_NEXT,
                    RELATION_AFTER } relation;
    const struct compound *left;
};

struct selector {
    struct selector *next; /* in a list with commas */
    const struct compound *last;
    int specificity;
    enum pseudo { PSEUDO_NONE, PSEUDO_BEFORE, PSEUDO_AFTER, PSEUDO_OTHER } pseudo;
};

/* A condition for rules, such as "(max-width: 600px)". */
struct media {
    struct media *next;
    const struct media *outer; /* that also has to be true, or NULL */
    struct text condition;
    bool matches;
};

struct cascade_layer {
    const struct atom *name;
    struct cascade_layer *parent, *children, *next;
    struct cascade_layer *first_active, *last_active, *next_active;
    int order;
};

struct layer_reference {
    struct layer_reference *next;
    struct cascade_layer *layer;
    const struct media *media;
};

struct rule {
    const struct declaration *declarations;
    const struct media *media; /* or NULL */
    const struct cascade_layer *layer; /* NULL for unlayered styles */
    bool is_default;           /* it is from the browser and not from the page */
    bool has_important;
};

/* One selector of a rule, in the list for its last tag, class or id. */
struct entry {
    struct entry *next;
    const struct selector *selector;
    const struct rule *rule;
    int order;
};
