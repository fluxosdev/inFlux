#include "browser.h"

/* This is as much as fits into whole pages, together with what malloc() adds. */
#define CHUNK_SIZE (0x40000 - 2 * sizeof(struct chunk))

struct chunk {
    struct chunk *next;
    size_t size; /* of the data */
    char data[] __attribute__((aligned(16)));
};

static void *way_out[5]; /* for the builtin functions below */
static bool has_way_out;

void *memory_get(size_t size, bool is_optional)
{
    struct system_info info;
    if (system_info(&info) != 0)
        return NULL;
    uint64_t kept = info.total_memory / (is_optional ? 4 : 8);
    if (info.free_memory < kept || size > info.free_memory - kept)
        return NULL;
    return malloc(size);
}

static _Noreturn void leave(void)
{
    if (!has_way_out) {
        fdprintf(STDERR, "browser: there is not enough memory\n");
        exit(1);
    }
    __builtin_longjmp(way_out, 1);
}

void scratch_need(struct scratch *scratch, size_t size)
{
    if (size <= scratch->size)
        return;
    size = size < 2 * scratch->size ? 2 * scratch->size : size < 0x4000 ? 0x4000 : size;
    void *larger = memory_get(size, false);
    if (!larger)
        leave();
    if (scratch->data)
        memcpy(larger, scratch->data, scratch->size);
    free(scratch->data);
    *scratch = (struct scratch){ larger, size };
}

void *arena_get(struct arena *arena, size_t size)
{
    size = (size + 15) & ~15ul;
    if (!arena->chunks || size > arena->chunks->size - arena->used) {
        size_t needed = size > CHUNK_SIZE / 4 ? size : CHUNK_SIZE;
        struct chunk *chunk = memory_get(sizeof(*chunk) + needed, false);
        if (!chunk)
            leave();
        chunk->size = needed;
        if (needed != CHUNK_SIZE && arena->chunks) { /* there still is room in the first one */
            chunk->next = arena->chunks->next;
            arena->chunks->next = chunk;
            memset(chunk->data, 0, size);
            return chunk->data;
        }
        chunk->next = arena->chunks;
        arena->chunks = chunk;
        arena->used = 0;
    }
    void *result = arena->chunks->data + arena->used;
    arena->used += size;
    memset(result, 0, size);
    return result;
}

char *arena_copy(struct arena *arena, const char *text, size_t length)
{
    char *copy = arena_get(arena, length + 1);
    memcpy(copy, text, length);
    return copy;
}

void arena_clear(struct arena *arena)
{
    while (arena->chunks) {
        struct chunk *chunk = arena->chunks;
        arena->chunks = chunk->next;
        free(chunk);
    }
    arena->used = 0;
}

/* This must not become a part of another function, as the jump changes the registers. */
__attribute__((noinline)) bool with_memory(void (*work)(void *context), void *context)
{
    has_way_out = true;
    if (__builtin_setjmp(way_out)) {
        has_way_out = false;
        return false;
    }
    work(context);
    has_way_out = false;
    return true;
}
