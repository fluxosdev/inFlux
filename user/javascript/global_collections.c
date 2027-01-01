#include "engine.h"

/* Map, Set, and their weak forms, which work in the same way here. */

/* Entries are in the order in which they came. Each has a number, which are rising, so that one
 * that goes through them finds its place again after some have been removed. */
struct entry {
    js_value key; /* JS_EMPTY if it has been removed */
    js_value value;
    uint32_t number;
    uint32_t next; /* the next one in the same list, counted from 1 */
};

struct js_table {
    struct entry *entries;
    uint32_t *lists; /* `room` of them, each with the first entry, counted from 1 */
    uint32_t count, room;
    uint32_t left;   /* that have not been removed */
    uint32_t next_number;
};

/* The same keys always become the same value: 0 for -0, and atoms for strings. */
static js_value to_key(js_value key)
{
    if (js_is(key, JS_STRING))
        return js_from_string(js_atom_from(js_as_string(key)));
    return js_is_number(key) && js_as_number(key) == 0 ? js_number(0) : key;
}

static uint32_t hash_of(js_value key)
{
    key ^= key >> 32;
    return (uint32_t)key * 0x9E3779B1u >> 4 ^ (uint32_t)(key >> 4);
}

static struct entry *find(const struct js_table *table, js_value key)
{
    if (table->left == 0)
        return NULL;
    key = to_key(key);
    for (uint32_t i = table->lists[hash_of(key) & (table->room - 1)]; i;
         i = table->entries[i - 1].next) {
        if (table->entries[i - 1].key == key)
            return &table->entries[i - 1];
    }
    return NULL;
}

static void add_to_list(struct js_table *table, uint32_t index)
{
    uint32_t *list = &table->lists[hash_of(table->entries[index].key) & (table->room - 1)];
    table->entries[index].next = *list;
    *list = index + 1;
}

static void free_memory(struct js_table *table)
{
    js_memory_free(table->entries, table->room * sizeof(struct entry));
    js_memory_free(table->lists, table->room * sizeof(uint32_t));
}

static void make_room(struct js_table *table)
{
    struct js_table old = *table;
    table->room = 8;
    while (table->room <= 2 * table->left)
        table->room *= 2;
    table->entries = js_memory_get(table->room * sizeof(struct entry));
    table->lists = js_memory_get(table->room * sizeof(uint32_t));
    memset(table->lists, 0, table->room * sizeof(uint32_t));
    table->count = 0;
    for (uint32_t i = 0; i < old.count; i++) {
        if (old.entries[i].key == JS_EMPTY)
            continue;
        table->entries[table->count] = old.entries[i];
        add_to_list(table, table->count++);
    }
    free_memory(&old);
}

static void set_entry(struct js_table *table, js_value key, js_value value)
{
    key = to_key(key);
    struct entry *entry = find(table, key);
    if (entry) {
        entry->value = value;
        return;
    }
    if (table->count == table->room)
        make_room(table);
    table->entries[table->count] = (struct entry){ key, value, table->next_number++, 0 };
    add_to_list(table, table->count++);
    table->left++;
}

static bool remove_entry(struct js_table *table, js_value key)
{
    struct entry *entry = find(table, key);
    if (!entry)
        return false;
    uint32_t index = (uint32_t)(entry - table->entries) + 1;
    uint32_t *link = &table->lists[hash_of(entry->key) & (table->room - 1)];
    while (*link != index)
        link = &table->entries[*link - 1].next;
    *link = entry->next;
    entry->key = entry->value = JS_EMPTY;
    table->left--;
    return true;
}

/* The first entry from a number on, or NULL. */
static struct entry *entry_from(const struct js_table *table, uint32_t number)
{
    uint32_t low = 0, high = table->count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (table->entries[middle].number < number)
            low = middle + 1;
        else
            high = middle;
    }
    while (low < table->count && table->entries[low].key == JS_EMPTY)
        low++;
    return low < table->count ? &table->entries[low] : NULL;
}

void js_collection_mark(const struct js_table *table)
{
    for (uint32_t i = 0; table && i < table->count; i++) {
        js_mark(table->entries[i].key);
        js_mark(table->entries[i].value);
    }
}

void js_collection_free(struct js_table *table)
{
    if (table)
        free_memory(table);
    js_memory_free(table, sizeof(*table));
}

/* --- What scripts see ------------------------------------------------------------------ */

enum { IS_MAP, IS_SET, IS_WEAK_MAP, IS_WEAK_SET };

static struct js_table *table_of(js_value self)
{
    if (!js_is_class(self, CLASS_MAP) && !js_is_class(self, CLASS_SET))
        js_throw(JS_TYPE_ERROR, "this is no Map or Set");
    return js_as_object(self)->table;
}

/* `option` says what it is. */
JS_FUNCTION(collection_new)
{
    bool is_map = option == IS_MAP || option == IS_WEAK_MAP;
    if (js.new_target == JS_UNDEFINED)
        js_throw(JS_TYPE_ERROR, "a Map or Set has to be made with new");
    struct js_object *object = js_make(is_map ? CLASS_MAP : CLASS_SET, js.object_prototype);
    struct js_table *table = js_memory_get(sizeof(*table));
    *table = (struct js_table){ 0 };
    object->table = table;
    if (js_is_nothing(arguments[0]))
        return js_from_object(object);
    js_value state[3], item;
    js_start_iteration(arguments[0], state);
    while (js_next_iteration(state, &item)) {
        js_check_time();
        if (is_map) {
            js_need_object(item);
            js_value key = js_get_at(item, 0);
            set_entry(table, key, js_get_at(item, 1));
        } else {
            set_entry(table, item, item);
        }
    }
    return js_from_object(object);
}

JS_FUNCTION(collection_get)
{
    const struct entry *entry = find(table_of(self), arguments[0]);
    return entry ? entry->value : JS_UNDEFINED;
}

JS_FUNCTION(collection_has)
{
    return js_boolean(find(table_of(self), arguments[0]));
}

JS_FUNCTION(collection_set)
{
    set_entry(table_of(self), arguments[0], arguments[1]);
    return self;
}

JS_FUNCTION(collection_add)
{
    set_entry(table_of(self), arguments[0], arguments[0]);
    return self;
}

JS_FUNCTION(collection_delete)
{
    return js_boolean(remove_entry(table_of(self), arguments[0]));
}

JS_FUNCTION(collection_clear)
{
    struct js_table *table = table_of(self);
    free_memory(table);
    table->entries = NULL;
    table->lists = NULL;
    table->count = table->room = table->left = 0;
    return JS_UNDEFINED;
}

JS_FUNCTION(collection_size)
{
    return js_number(table_of(self)->left);
}

JS_FUNCTION(collection_each)
{
    const struct js_table *table = table_of(self);
    const struct entry *entry;
    for (uint32_t number = 0; (entry = entry_from(table, number));) {
        js_value values[3] = { entry->value, entry->key, self };
        number = entry->number + 1;
        js_check_time();
        js_call(arguments[0], arguments[1], values, 3);
    }
    return JS_UNDEFINED;
}

JS_FUNCTION(collection_iterator)
{
    table_of(self);
    return js_from_object(js_new_iterator(self, ITERATE_COLLECTION, option));
}

bool js_collection_next(struct js_object *iterator, js_value *value)
{
    const struct entry *entry = entry_from(js_as_object(iterator->iterated)->table,
                                           iterator->position);
    if (!entry)
        return false;
    js_value pair[2] = { entry->key, entry->value };
    iterator->position = entry->number + 1;
    *value = iterator->yields == YIELD_KEYS ? pair[0] : iterator->yields == YIELD_VALUES
                 ? pair[1] : js_from_object(js_array_from(pair, 2));
    return true;
}

/* --- Sets with others, which only have to have the functions of one ------------------------- */

enum { SET_UNION, SET_INTERSECTION, SET_DIFFERENCE, SET_SYMMETRIC, SET_IS_SUBSET, SET_IS_SUPERSET,
       SET_IS_DISJOINT };

static struct js_table *to_table(js_value other, js_value *keeper)
{
    if (js_is_class(other, CLASS_SET) || js_is_class(other, CLASS_MAP))
        return js_as_object(other)->table;
    js_need_object(other);
    js_value keys = js_call_method(other, "keys", NULL, 0), next = js_get(keys, "next");
    *keeper = js_construct(js_get(js_global(), "Set"), NULL, 0, js_get(js_global(), "Set"));
    for (;;) {
        js_value result = js_call(next, keys, NULL, 0);
        js_check_time();
        if (js_to_boolean(js_get_atom(result, js.names.done)))
            return js_as_object(*keeper)->table;
        js_value key = js_get_atom(result, js.names.value);
        set_entry(js_as_object(*keeper)->table, key, key);
    }
}

JS_FUNCTION(set_operation)
{
    js_value keeper = JS_UNDEFINED, class = js_get(js_global(), "Set");
    const struct js_table *a = table_of(self), *b = to_table(arguments[0], &keeper);
    js_value set = js_construct(class, NULL, 0, class);
    struct js_table *result = js_as_object(set)->table;
    for (uint32_t i = 0; i < a->count; i++) {
        js_value key = a->entries[i].key;
        if (key == JS_EMPTY)
            continue;
        bool is_in_both = find(b, key);
        if ((option == SET_IS_SUBSET && !is_in_both) || (option == SET_IS_DISJOINT && is_in_both))
            return JS_FALSE;
        if (option == SET_UNION || is_in_both == (option == SET_INTERSECTION))
            set_entry(result, key, key);
    }
    if (option == SET_IS_SUBSET || option == SET_IS_DISJOINT)
        return JS_TRUE;
    for (uint32_t i = 0; i < b->count; i++) {
        js_value key = b->entries[i].key;
        if (key == JS_EMPTY)
            continue;
        if (option == SET_IS_SUPERSET && !find(a, key))
            return JS_FALSE;
        if (option == SET_UNION || (option == SET_SYMMETRIC && !find(a, key)))
            set_entry(result, key, key);
    }
    return option == SET_IS_SUPERSET ? JS_TRUE : set;
}

/* --- WeakRef, which keeps its object here ----------------------------------------------------- */

JS_FUNCTION(reference_new)
{
    struct js_object *reference = js_make(CLASS_PRIMITIVE, js.object_prototype);
    reference->primitive = js_from_object(js_need_object(arguments[0]));
    return js_from_object(reference);
}

JS_FUNCTION(reference_get)
{
    return js_is_class(self, CLASS_PRIMITIVE) ? js_as_object(self)->primitive : JS_UNDEFINED;
}

static void add_class(const char *name, int type, const struct js_member members[], size_t count)
{
    js_value prototype = js_add_class(name, collection_new, 0, JS_UNDEFINED);
    js_add_members(prototype, members, count);
    js_as_object(js_get_atom(prototype, js.names.constructor))->option = type;
    js_as_object(js_get_atom(prototype, js.names.constructor))->parameters = 1;
    js_put(js_as_object(prototype), js_from_symbol(js.to_string_tag), js_word(name),
           PROPERTY_CONFIGURABLE);
    if (type == IS_MAP || type == IS_SET) {
        js_put(js_as_object(prototype), js_from_symbol(js.iterator),
               js_get(prototype, type == IS_MAP ? "entries" : "values"), PROPERTY_HIDDEN);
        js_put_accessor(js_as_object(prototype), js_from_string(js_word_atom("size")),
                        js_new_function("size", collection_size, 0, 0), false,
                        PROPERTY_CONFIGURABLE);
    }
}

void js_add_collections(void)
{
    static const struct js_member map_members[] = {
        { "get", collection_get, 1 },
        { "set", collection_set, 2 },
        { "has", collection_has, 1 },
        { "delete", collection_delete, 1 },
        { "clear", collection_clear, 0 },
        { "forEach", collection_each, 2 },
        { "keys", collection_iterator, 0, YIELD_KEYS },
        { "values", collection_iterator, 0, YIELD_VALUES },
        { "entries", collection_iterator, 0, YIELD_BOTH },
    };
    static const struct js_member set_members[] = {
        { "add", collection_add, 1 },
        { "has", collection_has, 1 },
        { "delete", collection_delete, 1 },
        { "clear", collection_clear, 0 },
        { "forEach", collection_each, 2 },
        { "keys", collection_iterator, 0, YIELD_KEYS },
        { "values", collection_iterator, 0, YIELD_VALUES },
        { "entries", collection_iterator, 0, YIELD_BOTH },
        { "union", set_operation, 1, SET_UNION },
        { "intersection", set_operation, 1, SET_INTERSECTION },
        { "difference", set_operation, 1, SET_DIFFERENCE },
        { "symmetricDifference", set_operation, 1, SET_SYMMETRIC },
        { "isSubsetOf", set_operation, 1, SET_IS_SUBSET },
        { "isSupersetOf", set_operation, 1, SET_IS_SUPERSET },
        { "isDisjointFrom", set_operation, 1, SET_IS_DISJOINT },
    };
#define COUNT(list) (sizeof(list) / sizeof((list)[0]))
    add_class("Map", IS_MAP, map_members, COUNT(map_members));
    add_class("Set", IS_SET, set_members, COUNT(set_members));
    add_class("WeakMap", IS_WEAK_MAP, map_members, 4);
    add_class("WeakSet", IS_WEAK_SET, set_members, 3);
    js_value prototype = js_add_class("WeakRef", reference_new, 1, JS_UNDEFINED);
    js_put_word(js_as_object(prototype), "deref", js_new_function("deref", reference_get, 0, 0),
                PROPERTY_HIDDEN);
}
