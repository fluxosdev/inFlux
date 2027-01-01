#include <stddef.h>

#include "drivers/radeon/radeon.h"
#include "drivers/radeon/registers.h"
#include "lib/string.h"

/*
 * The programs that the card runs, in its own machine language, which AMD describes in "ATI
 * R700-Family Instruction Set Architecture". There is one for vertices, which only fetches them.
 * For pixels, there is one for every way to combine colour, texture and fog, made here from pieces.
 *
 * A program is a list of steps, 64 bits each. Some of these are clauses, which refer to
 * instructions of one kind that follow after the list. Registers and constants have four
 * components, and instructions for them come in groups that are carried out at once, usually one
 * per component.
 */

/* --- The machine language -------------------------------------------------- */

#define PROGRAM_SIZE 256 /* bytes, and what addresses of programs must be multiples of */
#define LIST_WORDS   16  /* at the start of each program, which is enough for all steps */

enum component { X, Y, Z, W, ZERO, ONE }; /* the last two only for exports and fetches */

/* Operands: registers, constants and special values are in one range of numbers. */
struct operand {
    uint32_t number;
    enum component component;
    bool negative;
};

#define REGISTER(number) (number)
#define CONSTANT(number) (256u + (number))

/* Instructions with two operands, or one. */
#define OP2_ADD   0x00u
#define OP2_MUL   0x01u
#define OP2_MOVE  0x19u
#define OP2_RECIPROCAL 0x66u
/* The only one with three, which multiplies the first two and adds the last one. */
#define OP3_MULTIPLY_ADD 0x10u

/* The last instruction of a group is marked. */
#define LAST_IN_GROUP (1u << 31)

/* Kinds of steps. */
#define STEP_TEXTURE     (1u << 23)
#define STEP_VERTEX      (2u << 23)
#define STEP_ARITHMETIC  (8u << 26)
#define STEP_EXPORT      (0x27u << 23)
#define STEP_LAST_EXPORT (0x28u << 23) /* of its type */
#define STEP_BARRIER     (1u << 31)    /* wait for the steps before */
#define END_OF_PROGRAM   (1u << 21)

#define EXPORT_PIXEL     (0u << 13)
#define EXPORT_POSITION  (1u << 13 | 60)
#define EXPORT_PARAMETER (2u << 13)

struct program {
    uint32_t *words;
    unsigned steps;
    unsigned end; /* of the clauses so far, in words */
    unsigned clause; /* where the current one starts */
};

static void start_program(struct program *program, uint32_t *words)
{
    memset(words, 0, PROGRAM_SIZE);
    *program = (struct program){ .words = words, .end = LIST_WORDS };
}

static void add_step(struct program *program, uint32_t low, uint32_t high)
{
    program->words[program->steps * 2] = low;
    program->words[program->steps * 2 + 1] = high | STEP_BARRIER;
    program->steps++;
}

static void end_program(struct program *program)
{
    program->words[program->steps * 2 - 1] |= END_OF_PROGRAM;
}

/* Pass on a register, with components in some order. */
static void export(struct program *program, uint32_t kind, uint32_t type, uint32_t number,
                   uint32_t source)
{
    add_step(program, type | number | source << 15 | 3u << 30,
             kind | X << 0 | Y << 3 | Z << 6 | W << 9);
}

/* --- Fetching -------------------------------------------------------------- */

static void start_fetching(struct program *program)
{
    program->end = (program->end + 3) & ~3u;
    program->clause = program->end;
}

static void end_fetching(struct program *program, uint32_t kind)
{
    unsigned count = (program->end - program->clause) / 4;
    add_step(program, program->clause / 2, kind | (count - 1) << 10);
}

/* Four numbers from a vertex, whose index is in X of register 0. */
static void fetch_vertex(struct program *program, uint32_t target, uint32_t offset)
{
    uint32_t *words = &program->words[program->end];
    uint32_t size = 16;
    words[0] = (size - 1) << 26;
    words[1] = target | X << 9 | Y << 12 | Z << 15 | W << 18 |
               0x23u << 22 | /* four floating point numbers */
               2u << 28 |    /* that are not scaled in any way */
               1u << 30;     /* and have signs */
    words[2] = offset | 1u << 19;
    words[3] = 0;
    program->end += 4;
}

/* The colour of the texture at X and Y of a register. */
static void sample_texture(struct program *program, uint32_t target, uint32_t place)
{
    uint32_t *words = &program->words[program->end];
    words[0] = 0x10 | place << 16;
    words[1] = target | X << 9 | Y << 12 | Z << 15 | W << 18 | 0xFu << 28;
    words[2] = X << 20 | Y << 23 | (uint32_t)ZERO << 26 | X << 29;
    words[3] = 0;
    program->end += 4;
}

/* --- Arithmetic ------------------------------------------------------------ */

static void start_arithmetic(struct program *program)
{
    program->clause = program->end;
}

static void end_group(struct program *program)
{
    program->words[program->end - 2] |= LAST_IN_GROUP;
}

static void end_arithmetic(struct program *program)
{
    unsigned count = (program->end - program->clause) / 2;
    if (count > 0)
        add_step(program, program->clause / 2, STEP_ARITHMETIC | (count - 1) << 18);
}

static uint32_t encode(struct operand operand)
{
    return operand.number | (uint32_t)operand.component << 10 | (uint32_t)operand.negative << 12;
}

/* Results of these are limited to the range from 0 to 1 if wanted. */
static void compute2(struct program *program, uint32_t operation, uint32_t target,
                     enum component component, bool limited, struct operand a, struct operand b)
{
    uint32_t *words = &program->words[program->end];
    words[0] = encode(a) | encode(b) << 13;
    words[1] = 1u << 4 | operation << 7 | target << 21 | (uint32_t)component << 29 |
               (uint32_t)limited << 31;
    program->end += 2;
}

static void multiply_add(struct program *program, uint32_t target, enum component component,
                         struct operand a, struct operand b, struct operand c)
{
    uint32_t *words = &program->words[program->end];
    words[0] = encode(a) | encode(b) << 13;
    words[1] = encode(c) | OP3_MULTIPLY_ADD << 13 | target << 21 | (uint32_t)component << 29 |
               1u << 31; /* limited */
    program->end += 2;
}

/* --- The programs ---------------------------------------------------------- */

static void make_vertex_shader(uint32_t *words)
{
    struct program program;
    start_program(&program, words);
    start_fetching(&program);
    fetch_vertex(&program, 1, offsetof(struct gpu_vertex, position));
    fetch_vertex(&program, 2, offsetof(struct gpu_vertex, colour));
    fetch_vertex(&program, 3, offsetof(struct gpu_vertex, texture)); /* and fog */
    end_fetching(&program, STEP_VERTEX);
    export(&program, STEP_LAST_EXPORT, EXPORT_POSITION, 0, 1);
    export(&program, STEP_EXPORT, EXPORT_PARAMETER, 0, 2);
    export(&program, STEP_LAST_EXPORT, EXPORT_PARAMETER, 1, 3);
    end_program(&program);
}

/* The registers of a program for pixels. The first two are what the one for vertices has
 * exported. */
#define FRAGMENT 0 /* the colour, and also the result */
#define PLACE    1 /* in the texture, and fog as W */
#define TEXEL    2
#define DELTA    3

static struct operand get(uint32_t number, enum component component)
{
    return (struct operand){ number, component, false };
}

static struct operand minus(uint32_t number, enum component component)
{
    return (struct operand){ number, component, true };
}

static void read_texture(struct program *program)
{
    start_arithmetic(program);
    compute2(program, OP2_RECIPROCAL, REGISTER(PLACE), Z, false, get(REGISTER(PLACE), Z),
             get(REGISTER(PLACE), Z));
    end_group(program);
    compute2(program, OP2_MUL, REGISTER(PLACE), X, false, get(REGISTER(PLACE), X),
             get(REGISTER(PLACE), Z));
    compute2(program, OP2_MUL, REGISTER(PLACE), Y, false, get(REGISTER(PLACE), Y),
             get(REGISTER(PLACE), Z));
    end_group(program);
    end_arithmetic(program);

    start_fetching(program);
    sample_texture(program, TEXEL, PLACE);
    end_fetching(program, STEP_TEXTURE);
}

/* What has to be computed before the group of combine(), for one component. Those that go from one
 * colour to another need the difference between them. */
static bool prepare(struct program *program, enum gpu_combination combination,
                    enum component component)
{
    if (combination != GPU_BLEND && combination != GPU_DECAL)
        return false;
    uint32_t end = combination == GPU_BLEND ? CONSTANT(RADEON_TEXTURE_CONSTANT) : REGISTER(TEXEL);
    compute2(program, OP2_ADD, REGISTER(DELTA), component, false, get(end, component),
             minus(REGISTER(FRAGMENT), component));
    return true;
}

static bool combine(struct program *program, enum gpu_combination combination,
                    enum component component)
{
    struct operand fragment = get(REGISTER(FRAGMENT), component);
    struct operand texel = get(REGISTER(TEXEL), component);
    struct operand delta = get(REGISTER(DELTA), component);
    switch (combination) {
    case GPU_TEXTURE:
        compute2(program, OP2_MOVE, REGISTER(FRAGMENT), component, true, texel, texel);
        return true;
    case GPU_MODULATE:
        compute2(program, OP2_MUL, REGISTER(FRAGMENT), component, true, texel, fragment);
        return true;
    case GPU_ADD:
        compute2(program, OP2_ADD, REGISTER(FRAGMENT), component, true, texel, fragment);
        return true;
    case GPU_BLEND:
        multiply_add(program, REGISTER(FRAGMENT), component, texel, delta, fragment);
        return true;
    case GPU_DECAL:
        multiply_add(program, REGISTER(FRAGMENT), component, get(REGISTER(TEXEL), W), delta,
                     fragment);
        return true;
    default:
        return false;
    }
}

typedef bool piece(struct program *program, enum gpu_combination combination,
                   enum component component);

/* Make a group for all components. */
static void add_group(struct program *program, piece *add, enum gpu_combination colour,
                      enum gpu_combination alpha)
{
    bool is_used = false;
    for (enum component component = X; component <= Z; component++)
        is_used |= add(program, colour, component);
    is_used |= add(program, alpha, W);
    if (is_used)
        end_group(program);
}

static void add_fog(struct program *program)
{
    for (enum component component = X; component <= Z; component++)
        compute2(program, OP2_ADD, REGISTER(DELTA), component, false,
                 get(REGISTER(FRAGMENT), component), minus(CONSTANT(RADEON_FOG_COLOUR), component));
    end_group(program);
    for (enum component component = X; component <= Z; component++)
        multiply_add(program, REGISTER(FRAGMENT), component, get(REGISTER(PLACE), W),
                     get(REGISTER(DELTA), component), get(CONSTANT(RADEON_FOG_COLOUR), component));
    end_group(program);
}

static void make_pixel_shader(uint32_t *words, bool has_texture, enum gpu_combination colour,
                              enum gpu_combination alpha, bool has_fog)
{
    struct program program;
    start_program(&program, words);
    if (has_texture)
        read_texture(&program);
    start_arithmetic(&program);
    if (has_texture) {
        add_group(&program, prepare, colour, alpha);
        add_group(&program, combine, colour, alpha);
    }
    if (has_fog)
        add_fog(&program);
    end_arithmetic(&program);
    export(&program, STEP_LAST_EXPORT, EXPORT_PIXEL, 0, FRAGMENT);
    end_program(&program);
}

/* --- Where they are -------------------------------------------------------- */

/* The one for vertices, those without a texture, and those with one. */
#define PROGRAMS (1 + 2 + GPU_COMBINATIONS * GPU_DECAL * 2)

_Static_assert(PROGRAMS * PROGRAM_SIZE <= RADEON_STAGING_SIZE, "they are copied from there");

static unsigned number_with_texture(unsigned colour, unsigned alpha, unsigned fog)
{
    return 3 + (colour * GPU_DECAL + alpha) * 2 + fog;
}

const char *radeon_load_shaders(struct radeon *card)
{
    uint32_t *words = card->staging.data;
    const unsigned size = PROGRAM_SIZE / sizeof(*words);
    make_vertex_shader(words);
    for (unsigned fog = 0; fog < 2; fog++) {
        make_pixel_shader(words + (1 + fog) * size, false, GPU_FRAGMENT, GPU_FRAGMENT, fog);
        for (unsigned colour = 0; colour < GPU_COMBINATIONS; colour++) {
            for (unsigned alpha = 0; alpha < GPU_DECAL; alpha++)
                make_pixel_shader(words + number_with_texture(colour, alpha, fog) * size, true,
                                  colour, alpha, fog);
        }
    }
    card->shaders = radeon_allocate(card, PROGRAMS * PROGRAM_SIZE);
    if (!card->shaders)
        return "memory is exhausted";
    if (!radeon_copy(card, card->shaders, card->staging.address, PROGRAMS * PROGRAM_SIZE) ||
        !radeon_wait(card, radeon_submit(card)))
        return "it does not copy memory";
    return NULL;
}

uint64_t radeon_vertex_shader(const struct radeon *card)
{
    return card->shaders;
}

uint64_t radeon_pixel_shader(const struct radeon *card, const struct gpu_draw *draw)
{
    unsigned fog = draw->has_fog ? 1 : 0;
    unsigned number = draw->texture < 0 ? 1 + fog
                    : number_with_texture(draw->combine_colour, draw->combine_alpha, fog);
    return card->shaders + number * PROGRAM_SIZE;
}
