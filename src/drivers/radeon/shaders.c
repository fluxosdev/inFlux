#include <stddef.h>

#include "drivers/radeon/radeon.h"
#include "drivers/radeon/registers.h"
#include "lib/string.h"

/*
 * The programs that the card runs, in its own machine language, which AMD describes in "ATI
 * R700-Family Instruction Set Architecture". There is one for vertices, which only fetches them.
 * For pixels, there is one for every way to combine colour, texture and fog, made here from pieces,
 * and another one that softens corners on the way to the screen.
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
#define SPECIAL_ZERO     248u
#define SPECIAL_ONE      249u /* as a floating point number */

/* Instructions with two operands, or one. */
#define OP2_ADD   0x00u
#define OP2_MUL   0x01u
#define OP2_FLOOR 0x14u
#define OP2_MOVE  0x19u
#define OP2_DOT4  0x50u /* of four components, which takes the whole group */
#define OP2_RECIPROCAL 0x66u
/* Those with three. The first one multiplies the first two and adds the last one. The other one gives
 * the second one if the first one is 0, and otherwise the last one. */
#define OP3_MULTIPLY_ADD 0x10u
#define OP3_IF_ZERO      0x18u

/* For those with two operands. Without it, only other instructions of the group use the result. */
#define WRITES_RESULT (1u << 4)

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

static void start_program(struct program *program, uint32_t *words, uint32_t size)
{
    memset(words, 0, size);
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

/* The colour of the texture at X and Y of a register, which go from 0 to 1, or count its pixels. */
static void sample_texture(struct program *program, uint32_t target, uint32_t place,
                           bool counts_pixels)
{
    uint32_t *words = &program->words[program->end];
    words[0] = 0x10 | place << 16;
    words[1] = target | X << 9 | Y << 12 | Z << 15 | W << 18 | (counts_pixels ? 0 : 0xFu << 28);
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
    words[1] = WRITES_RESULT | operation << 7 | target << 21 | (uint32_t)component << 29 |
               (uint32_t)limited << 31;
    program->end += 2;
}

static void compute3(struct program *program, uint32_t operation, uint32_t target,
                     enum component component, bool limited, struct operand a, struct operand b,
                     struct operand c)
{
    uint32_t *words = &program->words[program->end];
    words[0] = encode(a) | encode(b) << 13;
    words[1] = encode(c) | operation << 13 | target << 21 | (uint32_t)component << 29 |
               (uint32_t)limited << 31;
    program->end += 2;
}

static void multiply_add(struct program *program, uint32_t target, enum component component,
                         struct operand a, struct operand b, struct operand c)
{
    compute3(program, OP3_MULTIPLY_ADD, target, component, true, a, b, c);
}

/* --- The programs ---------------------------------------------------------- */

static void make_vertex_shader(uint32_t *words)
{
    struct program program;
    start_program(&program, words, PROGRAM_SIZE);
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
    sample_texture(program, TEXEL, PLACE, false);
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
    start_program(&program, words, PROGRAM_SIZE);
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

/* --- Softening corners ----------------------------------------------------- */

/*
 * This does the same as smooth_corners() in user/bin/desktop/screen.c, and has to give the same
 * colours. Only the upper four bits of each component are compared, so these make a single number for
 * each pixel. A pixel is at a corner if exactly one of its neighbours to the left and right is
 * different, and exactly one above and below, and both of these are equal.
 *
 * In a group, the instructions must not read the same component of different registers as the same
 * operand. Here that is so because each component is mostly computed from the same one of others.
 */

#define SMOOTH_SIZE (4 * PROGRAM_SIZE)

/* What comes from one 8-bit number to the next is 1/255. Something is added before rounding down, as
 * the results are not exact. */
enum { UPPER_BITS, WEIGHTS, MIXING };

const uint32_t radeon_smooth_constants[3][4] = {
    [UPPER_BITS] = { 0x417F0000, 0x3C000000, 0, 0 },           /* 255 / 16, 1 / 128 */
    [WEIGHTS] = { 0x43800000, 0x41800000, 0x3F800000, 0 },     /* 256, 16, 1 */
    [MIXING] = { 0x41FF0000, 0x3D800000, 0x3B808081, 0x40C00000 }, /* 255 / 8, 1 / 16, 1 / 255, 6 */
};

enum {
    CENTRE = 0, /* and the result */
    /* PLACE is 1, here in pixels */
    LEFT = 2,
    RIGHT,
    ABOVE,
    BELOW,
    SCRATCH,
    NUMBERS,     /* those for the four neighbours, in this order */
    DIFFERENCES, /* between these and the one for the centre */
    TESTS,
    MIXED,
    SMOOTH_REGISTERS,
};

_Static_assert(SMOOTH_REGISTERS == RADEON_SMOOTH_REGISTERS, "the card reserves that many");

/* The same for red, green and blue. */
static void compute_colour2(struct program *program, uint32_t operation, uint32_t target,
                            uint32_t a, struct operand b)
{
    for (enum component component = X; component <= Z; component++)
        compute2(program, operation, target, component, false, get(a, component), b);
    end_group(program);
}

static void scale_colour(struct program *program, uint32_t target, uint32_t source,
                         struct operand factor, struct operand summand)
{
    for (enum component component = X; component <= Z; component++)
        compute3(program, OP3_MULTIPLY_ADD, target, component, false, get(source, component),
                 factor, summand);
    end_group(program);
}

static void add_colours(struct program *program, uint32_t target, uint32_t a, uint32_t b)
{
    for (enum component component = X; component <= Z; component++)
        compute2(program, OP2_ADD, target, component, false, get(a, component), get(b, component));
    end_group(program);
}

/* Take the colour of one register if a number is 0, and otherwise that of the other one. */
static void choose_colour(struct program *program, uint32_t target, struct operand number,
                          uint32_t if_zero, uint32_t otherwise)
{
    for (enum component component = X; component <= Z; component++)
        compute3(program, OP3_IF_ZERO, target, component, false, number, get(if_zero, component),
                 get(otherwise, component));
    end_group(program);
}

/* Make a number of the upper bits of a colour, and put it into some components, which are bits. */
static void make_number(struct program *program, uint32_t target, unsigned components,
                        uint32_t colour)
{
    scale_colour(program, SCRATCH, colour, get(CONSTANT(UPPER_BITS), X),
                 get(CONSTANT(UPPER_BITS), Y));
    compute_colour2(program, OP2_FLOOR, SCRATCH, SCRATCH, get(SPECIAL_ZERO, X));
    for (enum component component = X; component <= W; component++) {
        uint32_t source = component == W ? SPECIAL_ZERO : SCRATCH;
        compute2(program, OP2_DOT4, target, component, false, get(source, component),
                 get(CONSTANT(WEIGHTS), component));
        if (!(components >> component & 1))
            program->words[program->end - 1] &= ~WRITES_RESULT;
    }
    end_group(program);
}

static void read_neighbours(struct program *program)
{
    static const struct {
        int x, y;
    } steps[] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
    start_arithmetic(program);
    for (uint32_t i = 0; i < 4; i++) {
        struct operand x = { steps[i].x ? SPECIAL_ONE : SPECIAL_ZERO, X, steps[i].x < 0 };
        struct operand y = { steps[i].y ? SPECIAL_ONE : SPECIAL_ZERO, X, steps[i].y < 0 };
        compute2(program, OP2_ADD, LEFT + i, X, false, get(PLACE, X), x);
        compute2(program, OP2_ADD, LEFT + i, Y, false, get(PLACE, Y), y);
        end_group(program);
    }
    end_arithmetic(program);

    start_fetching(program);
    sample_texture(program, CENTRE, PLACE, true);
    for (uint32_t i = 0; i < 4; i++)
        sample_texture(program, LEFT + i, LEFT + i, true);
    end_fetching(program, STEP_TEXTURE);
}

static void make_smooth_shader(uint32_t *words)
{
    struct program program;
    start_program(&program, words, SMOOTH_SIZE);
    read_neighbours(&program);

    start_arithmetic(&program);
    for (uint32_t i = 0; i < 4; i++)
        make_number(&program, NUMBERS, 1u << i, LEFT + i);
    make_number(&program, DIFFERENCES, 0xF, CENTRE);
    for (enum component component = X; component <= W; component++)
        compute2(&program, OP2_ADD, DIFFERENCES, component, false, get(NUMBERS, component),
                 minus(DIFFERENCES, component));
    end_group(&program);

    /* The first two are 0 if at least one neighbour is equal to the centre. Then the sum is the
     * difference of the other one, or 0 if both are equal. */
    compute2(&program, OP2_MUL, TESTS, X, false, get(DIFFERENCES, X), get(DIFFERENCES, Y));
    compute2(&program, OP2_MUL, TESTS, Y, false, get(DIFFERENCES, Z), get(DIFFERENCES, W));
    compute2(&program, OP2_ADD, TESTS, Z, false, get(DIFFERENCES, X), get(DIFFERENCES, Y));
    compute2(&program, OP2_ADD, TESTS, W, false, get(DIFFERENCES, Z), get(DIFFERENCES, W));
    end_group(&program);

    /* Six parts of the centre, and one of each of the neighbours that are different. */
    choose_colour(&program, SCRATCH, get(DIFFERENCES, Y), LEFT, RIGHT);
    for (enum component component = X; component <= Z; component++)
        compute3(&program, OP3_MULTIPLY_ADD, MIXED, component, false, get(CENTRE, component),
                 get(CONSTANT(MIXING), W), get(SCRATCH, component));
    end_group(&program);
    choose_colour(&program, SCRATCH, get(DIFFERENCES, W), ABOVE, BELOW);
    add_colours(&program, MIXED, MIXED, SCRATCH);
    scale_colour(&program, MIXED, MIXED, get(CONSTANT(MIXING), X), get(CONSTANT(MIXING), Y));
    compute_colour2(&program, OP2_FLOOR, MIXED, MIXED, get(SPECIAL_ZERO, X));
    compute_colour2(&program, OP2_MUL, MIXED, MIXED, get(CONSTANT(MIXING), Z));

    /* Only use that if all the conditions are met. */
    compute2(&program, OP2_ADD, SCRATCH, X, false, get(TESTS, Z), minus(TESTS, W));
    end_group(&program);
    choose_colour(&program, MIXED, get(SCRATCH, X), MIXED, CENTRE);
    choose_colour(&program, MIXED, get(TESTS, X), MIXED, CENTRE);
    choose_colour(&program, MIXED, get(TESTS, Y), MIXED, CENTRE);
    choose_colour(&program, CENTRE, get(TESTS, Z), CENTRE, MIXED);
    end_arithmetic(&program);
    export(&program, STEP_LAST_EXPORT, EXPORT_PIXEL, 0, CENTRE);
    end_program(&program);
}

/* --- Where they are -------------------------------------------------------- */

/* The one for vertices, those without a texture, and those with one. The one for corners follows. */
#define PROGRAMS (1 + 2 + GPU_COMBINATIONS * GPU_DECAL * 2)
#define ALL_SIZE (PROGRAMS * PROGRAM_SIZE + SMOOTH_SIZE)

_Static_assert(ALL_SIZE <= RADEON_STAGING_SIZE, "they are copied from there");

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
    make_smooth_shader(words + PROGRAMS * size);
    card->shaders = radeon_allocate(card, ALL_SIZE);
    if (!card->shaders)
        return "memory is exhausted";
    if (!radeon_copy(card, card->shaders, card->staging.address, ALL_SIZE) ||
        !radeon_wait(card, radeon_submit(card)))
        return "it does not copy memory";
    return NULL;
}

uint64_t radeon_vertex_shader(const struct radeon *card)
{
    return card->shaders;
}

uint64_t radeon_smooth_shader(const struct radeon *card)
{
    return card->shaders + PROGRAMS * PROGRAM_SIZE;
}

uint64_t radeon_pixel_shader(const struct radeon *card, const struct gpu_draw *draw)
{
    unsigned fog = draw->has_fog ? 1 : 0;
    unsigned number = draw->texture < 0 ? 1 + fog
                    : number_with_texture(draw->combine_colour, draw->combine_alpha, fog);
    return card->shaders + number * PROGRAM_SIZE;
}
