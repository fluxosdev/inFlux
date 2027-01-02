#pragma once

#include "browser.h"
#include <javascript.h>

/*
 * What the files for scripts have in common:
 *
 *   script.c     runs the scripts of a page, in the right order
 *   window.c     has what belongs to the window, such as timers
 *   events.c     tells scripts what happens
 *   dom.c        has the objects for the tree of elements
 *   elements.c   has what is special about elements: forms, pictures, styles and sizes
 *   library.js   is a script itself, with what is easier to write like that
 *
 * The functions for scripts can throw exceptions, which means that they do not return.
 */

/* The types for js_host_object(). */
enum object_type {
    OBJECT_TARGET = 1, /* a struct target */
    OBJECT_EVENT,      /* a struct page_event */
    OBJECT_LIST,       /* a struct list, see dom.c */
    /* The next ones have a struct node. */
    OBJECT_CLASSES,
    OBJECT_DATASET,
    OBJECT_STYLE,
    OBJECT_COMPUTED_STYLE,
    OBJECT_STORE, /* one of the two stores in script.c */
};

/* Something that events can happen to. For a node, this is there as long as its object is. */
struct target {
    struct target *next, *previous; /* in the list of all */
    enum target_kind { TARGET_NODE, TARGET_DOCUMENT, TARGET_WINDOW, TARGET_OTHER } kind;
    struct node *node;   /* or NULL */
    js_value object;     /* what scripts see */
    struct listener *listeners;
};

/* --- script.c -------------------------------------------------------------- */

/* The page whose scripts are running, or are still needed. */
struct page *script_page(void);

/* Call a function that can throw an exception, which is reported then. This is possible from a
 * script and also from outside. Returns false if it has not been done, or not completely. */
bool script_call(void (*work)(void *context), void *context);

/* A <script> has come into the page, or has got a source. */
void script_found(struct node *node);

/* Put what document.write() has got so far into the page. */
void script_finish_writing(void);

/* A text for scripts, such as of an attribute. NULL becomes an empty one. */
js_value text_value(const char *text);
/* A value as a text that is only there until the next script runs. Undefined is an empty one. */
const char *value_text(js_value value);

/* --- window.c -------------------------------------------------------------- */

/* Add what belongs to the window. Returns an object with functions for the script in library.c. */
js_value globals_open(void);
void browser_wake_scripts(void);
void requests_add(js_value native);
bool requests_step(void);
void requests_mark(void);
void requests_close(void);
void globals_close(void);
void globals_mark(void);
/* Run the timers whose time has come. Returns whether there are any. */
bool globals_step(void);

/* --- events.c -------------------------------------------------------------- */

struct page_event {
    bool bubbles, cancelable, is_trusted;
    bool is_prevented, is_stopped, is_stopped_here, is_running;
    bool is_passive; /* the function that is called now cannot prevent anything */
    int phase;
    double time;
};

void events_open(void);
void events_close(void);
/* Afterwards, the document is there too. */
void events_start(js_value document);
/* Call js_mark() for all that can still get an event. */
void events_mark(void);
/* These two are for the host of the library. */
void target_reached(struct target *target);
void target_lost(struct target *target);

/* The prototype of everything that has addEventListener(). */
js_value event_target_prototype(void);
/* Make an object for a target that is not there yet. */
js_value target_object(enum target_kind kind, struct node *node, js_value prototype);

/* Add what sets functions such as `onclick` to a prototype. */
void events_add_handlers(js_value prototype);
/* An attribute has changed, which could be such a function. */
void event_attribute_changed(struct node *node, const char *name);
/* These elements have been added, which could have such attributes. */
void events_look_for(const struct node *top);

/* --- dom.c ----------------------------------------------------------------- */

void dom_open(void);
void dom_mark(void);
/* These two are for the host of the library. */
struct list;
void list_reached(struct list *list);
void list_lost(struct list *list);
/* Returns null for NULL. */
js_value node_object(struct node *node);
/* Returns NULL if it is no node. That of the document is its root. */
struct node *node_of(js_value value);
/* The same, but throws an exception. */
struct node *need_node(js_value value);
struct node *need_element(js_value value);
bool node_is_in_page(const struct node *node);

/* What marks the other nodes of a tree that is not in the page, so that they stay with this one. */
void tree_reached(struct node *node);

/* A list of nodes for scripts. `fits` says which nodes below `top` are in it. It always is up to
 * date, and the numbers of its members are only found out again after a change. */
typedef bool list_test(const struct node *node, const struct node *top, const struct atom *name);
js_value list_object(struct node *top, list_test *fits, const struct atom *name);

/* Change an attribute, with all that follows from that. NULL removes it. */
void change_attribute(struct node *node, const char *name, const char *value);
/* Put tags into the page after a node, or at the end if that is NULL, as document.write() does.
 * Returns the last one of them. */
struct node *insert_written(struct node *after, const char *text, size_t length);
/* The first element with this id, or NULL. */
struct node *find_id(struct node *top, const struct atom *id);

/* --- elements.c ------------------------------------------------------------ */

/* Add what is special about elements to their prototype, and the classes for some of them. */
void elements_open(js_value element, js_value html_element);
/* The prototype for a tag, or JS_UNDEFINED if there is nothing special about it. */
js_value element_prototype(enum tag tag);
void elements_mark(void);
/* The names of the fields of a form, which can be used like properties of it. */
extern const struct js_names form_names;
js_value computed_style(struct node *node);

/* --- library.c ------------------------------------------------------------- */

extern const char script_library[];
