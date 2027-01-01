#include "engine.h"

/*
 * The memory of the scripts. It comes in large chunks, which are divided into blocks. All parts of
 * a block have the same size, and are either cells or memory that belongs to them. What is larger
 * than that is cut from other chunks, and what would nearly fill one comes from the host directly.
 * So the host only has to do with large pieces, which it can give back to the system at the end.
 *
 * To find out what is still needed, everything that can be reached from the global object and the
 * stack is marked. For the stack of C it is not known what is an address, so everything that looks
 * like one is taken for it. In the worst case, something is kept for longer than necessary.
 */

#define BLOCK_SIZE  0x10000ul
#define CHUNK_SIZE  (16 * BLOCK_SIZE)
#define MAX_CHUNKS  1024
#define MAX_SMALL   2048
#define CELL_STEP   16
#define CELL_SIZES  (MAX_CELL / CELL_STEP)
#define MAX_MEDIUM  0x40000
#define SIZES       52 /* up to MAX_MEDIUM, see round_size() */

struct block {
    struct block *next;
    uint32_t part_size;
    bool has_cells;
} __attribute__((aligned(64)));

struct part { /* that is free */
    struct js_cell cell;
    struct part *next;
};

/* A chunk that parts larger than MAX_SMALL are cut from. */
struct store {
    struct store *next;
    size_t unused;
};

struct large {
    struct large *next, *previous;
    size_t size;
    size_t unused; /* so that what follows is aligned to 16 */
};

static struct {
    void *memory[MAX_CHUNKS];  /* as we have got them */
    char *blocks[MAX_CHUNKS];  /* where the first block starts */
    int chunk_count, block_count; /* the latter in the last chunk */
    struct block *cell_blocks;
    struct part *free_cells[CELL_SIZES + 1], *free_parts[SIZES];
    struct store *stores;
    char *store_at;    /* what is left of the first one */
    size_t store_left;
    struct large *large;

    /* Cells that are marked, but what they refer to is not yet. */
    const struct js_cell **waiting;
    size_t waiting_count, waiting_room;
} heap;

static void *get_memory(size_t size)
{
    void *memory = js.host.get_memory(size);
    if (!memory)
        js.host.fail(JS_NO_MEMORY);
    return memory;
}

static struct block *new_block(size_t part_size, bool has_cells)
{
    if (heap.chunk_count == 0 || heap.block_count == CHUNK_SIZE / BLOCK_SIZE) {
        if (heap.chunk_count == MAX_CHUNKS)
            js.host.fail(JS_NO_MEMORY);
        char *memory = get_memory(CHUNK_SIZE + BLOCK_SIZE);
        heap.memory[heap.chunk_count] = memory;
        heap.blocks[heap.chunk_count++] = memory + (-(uintptr_t)memory & (BLOCK_SIZE - 1));
        heap.block_count = 0;
    }
    struct block *block = (struct block *)(heap.blocks[heap.chunk_count - 1] +
                                           (size_t)heap.block_count++ * BLOCK_SIZE);
    *block = (struct block){ .part_size = (uint32_t)part_size, .has_cells = has_cells };
    if (has_cells) {
        block->next = heap.cell_blocks;
        heap.cell_blocks = block;
    }
    return block;
}

/* Get a part of this size, which is filled with something. */
static void *take(struct part **list, size_t size, bool has_cells)
{
    if (!*list) {
        struct block *block = new_block(size, has_cells);
        char *first = (char *)(block + 1);
        for (size_t i = (BLOCK_SIZE - sizeof(*block)) / size; i-- > 0;) {
            struct part *part = (struct part *)(first + i * size);
            *part = (struct part){ .next = *list };
            *list = part;
        }
    }
    struct part *part = *list;
    *list = part->next;
    js.used += size;
    return part;
}

void *js_cell_get(enum js_kind kind, size_t size)
{
    size_t index = (size + CELL_STEP - 1) / CELL_STEP;
    void *memory = take(&heap.free_cells[index], index * CELL_STEP, true);
    memset(memory, 0, index * CELL_STEP);
    ((struct js_cell *)memory)->kind = (uint8_t)kind;
    return memory;
}

/* There are four sizes between a power of two and the next one. */
static size_t round_size(size_t size, int *index)
{
    *index = 0;
    size_t step = 16, rounded = 16;
    while (rounded < size) {
        rounded += step;
        (*index)++;
        if (rounded == 8 * step)
            step *= 2;
    }
    return rounded;
}

/* The same as take() for those that are larger. What is left of a chunk is not used any more when
 * another one is started. */
static void *take_medium(struct part **list, size_t size)
{
    js.used += size;
    struct part *part = *list;
    if (part) {
        *list = part->next;
        return part;
    }
    if (heap.store_left < size) {
        struct store *store = get_memory(CHUNK_SIZE);
        store->next = heap.stores;
        heap.stores = store;
        heap.store_at = (char *)(store + 1);
        heap.store_left = CHUNK_SIZE - sizeof(*store);
    }
    void *memory = heap.store_at;
    heap.store_at += size;
    heap.store_left -= size;
    return memory;
}

void *js_memory_get(size_t size)
{
    if (size <= MAX_MEDIUM) {
        int index;
        size = round_size(size, &index);
        return size <= MAX_SMALL ? take(&heap.free_parts[index], size, false)
                                 : take_medium(&heap.free_parts[index], size);
    }
    struct large *large = get_memory(sizeof(*large) + size);
    *large = (struct large){ .next = heap.large, .size = size };
    if (heap.large)
        heap.large->previous = large;
    heap.large = large;
    js.used += size;
    return large + 1;
}

void js_memory_free(void *memory, size_t size)
{
    if (!memory)
        return;
    if (size <= MAX_MEDIUM) {
        int index;
        js.used -= round_size(size, &index);
        struct part *part = memory;
        part->next = heap.free_parts[index];
        heap.free_parts[index] = part;
        return;
    }
    struct large *large = (struct large *)memory - 1;
    js.used -= large->size;
    *(large->previous ? &large->previous->next : &heap.large) = large->next;
    if (large->next)
        large->next->previous = large->previous;
    free(large);
}

void *js_memory_resize(void *memory, size_t old_size, size_t size)
{
    void *result = js_memory_get(size);
    if (memory)
        memcpy(result, memory, old_size < size ? old_size : size);
    js_memory_free(memory, old_size);
    return result;
}

/* --- Marking ------------------------------------------------------------------- */

void js_mark_cell(const void *address)
{
    struct js_cell *cell = (struct js_cell *)address;
    if (!cell || cell->is_marked)
        return;
    cell->is_marked = true;
    if (heap.waiting_count == heap.waiting_room) {
        size_t room = heap.waiting_room ? 2 * heap.waiting_room : 0x1000;
        heap.waiting = js_memory_resize(heap.waiting, heap.waiting_room * sizeof(*heap.waiting),
                                        room * sizeof(*heap.waiting));
        heap.waiting_room = room;
    }
    heap.waiting[heap.waiting_count++] = cell;
}

void js_mark(js_value value)
{
    if (js_is(value, JS_STRING) || js_is(value, JS_OBJECT) || js_is(value, JS_SYMBOL))
        js_mark_cell(js_address(value));
}

/* Mark what a cell refers to. */
static void mark_content(const struct js_cell *cell)
{
    switch ((enum js_kind)cell->kind) {
    case KIND_STRING: {
        const struct js_string *string = (const struct js_string *)cell;
        if (string->is_split) {
            js_mark_cell(string->left);
            js_mark_cell(string->right);
        }
        break;
    }
    case KIND_SYMBOL:
        js_mark_cell(((const struct js_symbol *)cell)->description);
        break;
    case KIND_OBJECT:
        js_object_mark((const struct js_object *)cell);
        break;
    case KIND_BOX:
        js_mark(((const struct js_box *)cell)->value);
        break;
    case KIND_ACCESSOR:
        js_mark(((const struct js_accessor *)cell)->getter);
        js_mark(((const struct js_accessor *)cell)->setter);
        break;
    case KIND_CODE:
        js_code_mark((const struct js_code *)cell);
        break;
    case KIND_SOURCE:
    case KIND_FREE:
        break;
    }
}

/* Mark the cell that an address is in, if it is one of a cell. */
static void mark_address(uintptr_t address)
{
    for (int i = 0; i < heap.chunk_count; i++) {
        uintptr_t start = (uintptr_t)heap.blocks[i];
        size_t blocks = i + 1 == heap.chunk_count ? (size_t)heap.block_count
                                                  : CHUNK_SIZE / BLOCK_SIZE;
        if (address < start || address >= start + blocks * BLOCK_SIZE)
            continue;
        const struct block *block = (const struct block *)(address & ~(BLOCK_SIZE - 1));
        uintptr_t first = (uintptr_t)(block + 1);
        if (!block->has_cells || address < first)
            return;
        size_t index = (address - first) / block->part_size;
        struct js_cell *cell = (struct js_cell *)(first + index * block->part_size);
        if (index < (BLOCK_SIZE - sizeof(*block)) / block->part_size && cell->kind != KIND_FREE)
            js_mark_cell(cell);
        return;
    }
}

/* This looks at memory that does not belong to variables, which tools that look for mistakes would
 * not like. */
__attribute__((no_sanitize_address)) void js_mark_words(const void *start, const void *end)
{
    for (const uintptr_t *word = start; word < (const uintptr_t *)end; word++) {
        uintptr_t address = *word, type = address >> 48;
        if (type == 0 || type == JS_STRING || type == JS_SYMBOL || type == JS_OBJECT)
            mark_address(address & 0xFFFFFFFFFFFF);
    }
}

static void free_content(struct js_cell *cell)
{
    if (cell->kind == KIND_STRING) {
        struct js_string *string = (struct js_string *)cell;
        if (string->is_outside)
            js_memory_free(string->bytes, ((size_t)string->length + 1) << string->is_wide);
    } else if (cell->kind == KIND_OBJECT) {
        js_object_free((struct js_object *)cell);
    } else if (cell->kind == KIND_CODE) {
        js_code_free((struct js_code *)cell);
    } else if (cell->kind == KIND_SOURCE) {
        struct js_source *source = (struct js_source *)cell;
        js_memory_free(source->text, source->length + 1);
    }
}

/* Free all cells that are not marked. */
static void sweep(void)
{
    memset(heap.free_cells, 0, sizeof(heap.free_cells));
    for (struct block *block = heap.cell_blocks; block; block = block->next) {
        struct part **list = &heap.free_cells[block->part_size / CELL_STEP];
        char *first = (char *)(block + 1);
        for (size_t i = (BLOCK_SIZE - sizeof(*block)) / block->part_size; i-- > 0;) {
            struct part *part = (struct part *)(first + i * block->part_size);
            if (part->cell.is_marked) {
                part->cell.is_marked = false;
                continue;
            }
            if (part->cell.kind != KIND_FREE) {
                free_content(&part->cell);
                js.used -= block->part_size;
            }
            *part = (struct part){ .next = *list };
            *list = part;
        }
    }
}

/* The registers that functions keep are on the stack because of the function that calls this. */
__attribute__((noinline)) static void collect(void)
{
    const char *here = __builtin_frame_address(0);
    js_mark_words(here, js.host.stack_end);
    js_stack_mark();
    js_mark_cell(js.global);
    js_mark_cell(js.variables);
    struct js_string *const *names = (struct js_string *const *)&js.names;
    for (size_t i = 0; i < sizeof(js.names) / sizeof(*names); i++)
        js_mark_cell(names[i]);
    struct js_symbol *const symbols[] = { js.iterator, js.has_instance, js.to_primitive,
                                          js.to_string_tag, js.async_iterator, js.fields };
    for (size_t i = 0; i < sizeof(symbols) / sizeof(symbols[0]); i++)
        js_mark_cell(symbols[i]);
    struct js_object *const prototypes[] = {
        js.object_prototype, js.function_prototype, js.array_prototype, js.string_prototype,
        js.number_prototype, js.boolean_prototype, js.symbol_prototype, js.iterator_prototype,
        js.array_iterator_prototype, js.promise_prototype, js.regexp_prototype,
        js.generator_prototype, js.buffer_prototype, js.async_function_prototype,
        js.generator_function_prototype,
    };
    for (size_t i = 0; i < sizeof(prototypes) / sizeof(prototypes[0]); i++)
        js_mark_cell(prototypes[i]);
    for (int i = 0; i < VIEW_KINDS; i++)
        js_mark_cell(js.view_prototypes[i]);
    for (int i = 0; i < JS_ERRORS; i++)
        js_mark_cell(js.error_prototypes[i]);
    js_mark(js.array_values);
    js_mark(js.iterator_next);
    js_mark(js.generator_next);
    js_mark(js.new_target);
    js_mark(js.thrown);
    js_jobs_mark();
    js.host.mark();
    while (heap.waiting_count > 0)
        mark_content(heap.waiting[--heap.waiting_count]);
    js_strings_forget();
    sweep();
    js.limit = 2 * js.used > JS_FIRST_LIMIT ? 2 * js.used : JS_FIRST_LIMIT;
}

void js_collect_maybe(void)
{
    if (js.used < js.limit)
        return;
    __builtin_unwind_init();
    collect();
    __asm__ volatile("" ::: "memory"); /* so this is no tail call */
}

void js_heap_close(void)
{
    for (struct block *block = heap.cell_blocks; block; block = block->next) {
        char *first = (char *)(block + 1);
        for (size_t i = 0; i < (BLOCK_SIZE - sizeof(*block)) / block->part_size; i++) {
            struct js_object *object = (struct js_object *)(first + i * block->part_size);
            if (object->cell.kind == KIND_OBJECT && object->class == CLASS_HOST)
                js.host.lost(object->data, object->type);
        }
    }
    while (heap.large) {
        struct large *large = heap.large;
        heap.large = large->next;
        free(large);
    }
    while (heap.stores) {
        struct store *store = heap.stores;
        heap.stores = store->next;
        free(store);
    }
    for (int i = 0; i < heap.chunk_count; i++)
        free(heap.memory[i]);
    memset(&heap, 0, sizeof(heap));
}
