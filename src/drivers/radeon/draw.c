#include <stddef.h>

#include "abi/display.h"
#include "abi/errno.h"
#include "drivers/radeon/radeon.h"
#include "drivers/radeon/registers.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/memory.h"
#include "mm/usercopy.h"

/*
 * Images, textures and triangles. Images and textures are stored row by row, and the depths of an
 * image in tiles, as the card cannot do that in another way. Programs never get to see those.
 *
 * To show an image, it is copied into the picture that the firmware has set up, whose rows can have
 * any distance, so the card could not always draw there directly.
 */

/* Rows of tiles. */
#define TILE_SIZE 8

struct texture {
    uint64_t address; /* 0 if there is none */
    uint64_t others;  /* where the levels after the first one start */
    uint32_t width, height, level_count;
};

struct gpu_context {
    struct radeon *card;
    unsigned starts; /* of the card, when this was created */
    unsigned width, height;
    uint64_t colours, depths; /* addresses, or 0 */
    uint64_t smoothed; /* the same for what is shown, if its corners are softened */
    struct texture textures[GPU_MAX_TEXTURES];
};

/* Whether the card still has what belongs to this. */
static bool is_alive(const struct gpu_context *context)
{
    return context->card->state == RADEON_RUNNING && context->card->starts == context->starts;
}

/* Every row starts with a new group. This has to be exactly so for the smaller levels of a texture,
 * as the card is only told where the first of them is, and works out the rest by itself. */
static uint32_t row_size(const struct radeon *card, uint32_t width) /* in pixels */
{
    return (uint32_t)align_up(width, card->group_size / sizeof(uint32_t));
}

/* --- What always stays the same -------------------------------------------- */

/* Mostly this switches off what is not used. The values are those that AMD's drivers use. */
static const struct {
    uint32_t address, value;
    unsigned count; /* of registers in a row that get this value */
} start_state[] = {
    /* The caches and queues. */
    { TA_CNTL_AUX, SYNC_GRADIENT | SYNC_WALKER | SYNC_ALIGNER | DISABLE_CUBE_ANISO, 1 },
    { VC_ENHANCE, 0, 1 },
    { SQ_DYN_GPR_CNTL_PS_FLUSH_REQ, 0x4000, 1 },
    { DB_DEBUG, 0, 1 },
    { DB_WATERMARKS, 0x420204, 1 },

    /* Vertices come one after the other, and every three are a triangle. */
    { VGT_PRIMITIVE_TYPE, TRIANGLE_LIST, 1 },
    { SQ_VTX_BASE_VTX_LOC, 0, 2 },
    { VGT_MAX_VTX_INDX, UINT32_MAX, 1 },
    { VGT_MAX_VTX_INDX + 4, 0, 1 },
    { VGT_INDX_OFFSET, 0, 2 },
    { VGT_OUTPUT_PATH_CNTL, 0, 13 },
    { VGT_ENHANCE, 4, 1 },
    { VGT_PRIMITIVEID_EN, 0, 1 },
    { VGT_MULTI_PRIM_IB_RESET_EN, 0, 1 },
    { VGT_INSTANCE_STEP_RATE_0, 0, 2 },
    { VGT_STRMOUT_EN, 0, 1 },
    { VGT_STRMOUT_EN + 4, 1, 1 }, /* do not look for vertices that occur more than once */
    { VGT_STRMOUT_EN + 8, 0, 1 },
    { VGT_STRMOUT_BUFFER_EN, 0, 1 },

    /* The program for vertices exports two parameters, and the one for pixels gets them. */
    { SQ_ESGS_RING_ITEMSIZE, 0, 9 },
    { SQ_PGM_START_FS, 0, 1 },
    { SQ_PGM_RESOURCES_FS, 0, 1 },
    { SQ_PGM_CF_OFFSET_PS, 0, 5 },
    { SQ_VTX_SEMANTIC_CLEAR, UINT32_MAX, 1 },
    { SQ_ALU_CONST_BUFFER_SIZE_PS_0, 0, 16 },
    { SQ_ALU_CONST_BUFFER_SIZE_VS_0, 0, 16 },
    { SQ_PGM_RESOURCES_VS, NUM_GPRS(RADEON_SHADER_REGISTERS) | DX10_CLAMP, 1 },
    { SPI_VS_OUT_ID_0, SEMANTIC(1) | SEMANTIC(2) << 8, 1 },
    { SPI_VS_OUT_ID_0 + 4, 0, 9 },
    { SPI_VS_OUT_CONFIG, VS_EXPORT_COUNT(1), 1 },
    { SPI_THREAD_GROUPING, 0, 1 },
    { SPI_PS_INPUT_CNTL_0, SEMANTIC(1) | DEFAULT_ONE, 1 },
    { SPI_PS_INPUT_CNTL_0 + 4, SEMANTIC(2), 1 },
    { SPI_PS_IN_CONTROL_0, NUM_INTERP(2) | PERSP_GRADIENT_ENA, 1 },
    { SPI_PS_IN_CONTROL_0 + 4, 0, 1 },
    { SPI_INTERP_CONTROL_0, 0, 1 },
    { SPI_INPUT_Z, 0, 1 },
    { SPI_FOG_CNTL, 0, 3 },

    /* From positions to pixels, whose centres are at .5. */
    { PA_CL_CLIP_CNTL, DX_LINEAR_ATTR_CLIP_ENA, 1 },
    { PA_CL_VTE_CNTL, VPORT_SCALE_OFFSET_ENA | VTX_W0_FMT, 1 },
    { PA_CL_VS_OUT_CNTL, 0, 1 },
    { PA_CL_NANINF_CNTL, 0, 1 },
    { PA_CL_GB_VERT_CLIP_ADJ, 0x3F800000, 4 }, /* 1.0 */
    { PA_SU_VTX_CNTL, PIX_CENTER_HALF | ROUND_TO_EVEN | QUANT_MODE_256TH, 1 },
    { PA_SU_POINT_SIZE, 0, 2 },
    { PA_SU_POINT_SIZE + 8, 8, 1 }, /* the width of lines */
    { PA_SC_LINE_STIPPLE, 0, 1 },
    { PA_SU_POLY_OFFSET_DB_FMT_CNTL, DEPTH_HAS_24_BITS, 1 },
    { PA_SU_POLY_OFFSET_CLAMP, 0, 1 },
    { PA_SC_SCREEN_SCISSOR_TL, 0, 1 },
    { PA_SC_SCREEN_SCISSOR_TL + 4, 8192 | 8192 << 16, 1 },
    { PA_SC_WINDOW_OFFSET, 0, 1 },
    { PA_SC_CLIPRECT_RULE, 0xFFFF, 1 },
    { PA_SC_EDGERULE, 0xAAAAAAAA, 1 },
    { PA_SC_GENERIC_SCISSOR_TL, WINDOW_OFFSET_DISABLE, 1 },
    { PA_SC_GENERIC_SCISSOR_TL + 4, 8192 | 8192 << 16, 1 },
    { PA_SC_VPORT_ZMIN_0, 0, 1 },
    { PA_SC_VPORT_ZMIN_0 + 4, 0x3F800000, 1 },
    { PA_SC_MPASS_PS_CNTL, 0, 1 },
    { PA_SC_MODE_CNTL, FORCE_EOV_CNTDWN_ENABLE | FORCE_EOV_REZ_ENABLE | ZMM_LINE_OFFSET |
                       VPORT_SCISSOR_ENABLE, 1 },
    { PA_SC_LINE_CNTL, 0, 2 },
    { PA_SC_AA_SAMPLE_LOCS_MCTX, 0, 2 },
    { PA_SC_AA_MASK, UINT32_MAX, 1 },

    /* Depths and colours. */
    { DB_STENCIL_CLEAR, 0, 2 },
    { DB_RENDER_CONTROL, ZPASS_INCREMENT_DISABLE, 1 },
    { DB_RENDER_OVERRIDE, DISABLE_HIERARCHY, 1 },
    { DB_HTILE_SURFACE, 0, 1 },
    { DB_SRESULTS_COMPARE_STATE0, 0, 3 },
    { DB_ALPHA_TO_MASK, 0xAA00, 1 },
    { SX_MISC, 0, 1 },
    { SX_SURFACE_SYNC, 0xF, 1 },
    { CB_SHADER_CONTROL, 1, 1 },
    { CB_SHADER_MASK, 0xF, 1 },
    { CB_CLRCMP_CONTROL, 0x1000000, 1 },
    { CB_CLRCMP_CONTROL + 4, 0, 1 },
    { CB_CLRCMP_CONTROL + 8, 0xFF, 1 },
    { CB_CLRCMP_CONTROL + 12, UINT32_MAX, 1 },
};

#define MAX_IN_A_ROW 16

const char *radeon_start_drawing(struct radeon *card)
{
    const unsigned count = sizeof(start_state) / sizeof(start_state[0]);
    if (!radeon_reserve(card, 8 + count * 3 + 128))
        return "it hangs";
    RADEON_EMIT(card, PACKET_CONTEXT_CONTROL, 1u << 31, 1u << 31);
    RADEON_SET(card, WAIT_UNTIL, WAIT_3D_IDLE);
    for (unsigned i = 0; i < count; i++) {
        uint32_t values[MAX_IN_A_ROW];
        for (unsigned j = 0; j < start_state[i].count; j++)
            values[j] = start_state[i].value;
        radeon_emit_registers(card, start_state[i].address, values, start_state[i].count);
    }
    card->next_vertices = 0;
    card->vertices_numbers[0] = card->vertices_numbers[1] = card->last_number;
    return radeon_wait(card, radeon_submit(card)) ? NULL : "it hangs";
}

/* --- Images ---------------------------------------------------------------- */

static void free_image(struct gpu_context *context)
{
    if (is_alive(context)) {
        radeon_free(context->card, context->colours);
        radeon_free(context->card, context->depths);
        radeon_free(context->card, context->smoothed);
    }
    context->colours = context->depths = context->smoothed = 0;
}

static uint64_t image_size(const struct gpu_context *context) /* in bytes */
{
    return (uint64_t)row_size(context->card, context->width) *
           align_up(context->height, TILE_SIZE) * sizeof(uint32_t);
}

static int resize(struct gpu_context *context, unsigned width, unsigned height)
{
    free_image(context);
    if (!is_alive(context))
        return -EIO;
    context->width = width;
    context->height = height;
    context->colours = radeon_allocate(context->card, image_size(context));
    context->depths = radeon_allocate(context->card, image_size(context)); /* the same amount */
    if (context->colours && context->depths)
        return 0;
    free_image(context);
    return -ENOMEM;
}

/* Draw into an image from now on, or into another one of the same size. */
static void emit_image(struct radeon *card, const struct gpu_context *context, uint64_t address)
{
    uint32_t rows = (uint32_t)align_up(context->height, TILE_SIZE) / TILE_SIZE;
    uint32_t columns = row_size(card, context->width) / TILE_SIZE;
    uint32_t size = PITCH_TILE_MAX(columns - 1) | SLICE_TILE_MAX(rows * columns - 1);
    uint32_t colours = (uint32_t)(address >> 8);
    RADEON_SET(card, CB_COLOR0_INFO,
               COLOR_FORMAT(FORMAT_8_8_8_8) | COLOR_ARRAY_MODE(ARRAY_LINEAR_ALIGNED) |
               COMP_SWAP_ALT | BLEND_CLAMP | SIMPLE_FLOAT | EXPORT_NORM, 0, 0, 0, 0, 0, 0, 0);
    RADEON_SET(card, CB_COLOR0_BASE, colours);
    RADEON_SET(card, CB_COLOR0_FRAG, colours);
    RADEON_SET(card, CB_COLOR0_TILE, colours);
    RADEON_SET(card, CB_COLOR0_SIZE, size);
    RADEON_SET(card, CB_COLOR0_VIEW, 0);
    RADEON_SET(card, CB_COLOR0_MASK, 0);

    RADEON_SET(card, DB_DEPTH_SIZE, size, 0); /* and DB_DEPTH_VIEW */
    RADEON_SET(card, DB_DEPTH_BASE, (uint32_t)(context->depths >> 8),
               DEPTH_X8_24 | DEPTH_ARRAY_MODE(ARRAY_1D_TILED_THIN1)); /* and DB_DEPTH_INFO */
    RADEON_SET(card, DB_PREFETCH_LIMIT, rows - 1);
    RADEON_SET(card, PA_SC_WINDOW_SCISSOR_TL, WINDOW_OFFSET_DISABLE,
               context->width | context->height << 16);
}

static int read_image(struct gpu_context *context, uint64_t user_colours)
{
    struct radeon *card = context->card;
    if (!is_alive(context))
        return -EIO;
    const uint32_t row = row_size(card, context->width) * sizeof(uint32_t);
    const uint32_t user_row = context->width * sizeof(uint32_t);
    const uint32_t rows_at_once = card->staging.size / row;
    for (uint32_t y = 0; y < context->height; y += rows_at_once) {
        uint32_t rows = context->height - y;
        if (rows > rows_at_once)
            rows = rows_at_once;
        if (!radeon_wait(card, card->staging_number) ||
            !radeon_copy(card, card->staging.address, context->colours + (uint64_t)y * row,
                         rows * row) ||
            !radeon_wait(card, radeon_submit(card)))
            return -EIO;
        for (uint32_t i = 0; i < rows; i++) {
            if (!copy_to_user(user_colours + (uint64_t)(y + i) * user_row,
                              (const uint8_t *)card->staging.data + (uint64_t)i * row, user_row))
                return -EFAULT;
        }
    }
    return 0;
}

/* --- Textures -------------------------------------------------------------- */

/* Something that is copied to the card in pieces. */
struct upload {
    struct radeon *card;
    uint64_t target;
    uint32_t size; /* of what is in the staging buffer */
};

/* Copy what there is so far, and get the staging buffer back. */
static bool finish_piece(struct upload *upload)
{
    struct radeon *card = upload->card;
    if (upload->size == 0)
        return true;
    if (!radeon_copy(card, upload->target, card->staging.address, upload->size))
        return false;
    card->staging_number = radeon_submit(card);
    upload->target += upload->size;
    upload->size = 0;
    return true;
}

static int upload_level(struct upload *upload, uint64_t user_colours, uint32_t width,
                        uint32_t height)
{
    struct radeon *card = upload->card;
    const uint32_t row = row_size(card, width) * sizeof(uint32_t);
    for (uint32_t y = 0; y < height; y++) {
        if (upload->size + row > card->staging.size && !finish_piece(upload))
            return -EIO;
        if (upload->size == 0 && !radeon_wait(card, card->staging_number))
            return -EIO;
        if (!copy_from_user((uint8_t *)card->staging.data + upload->size,
                            user_colours + (uint64_t)y * width * sizeof(uint32_t),
                            width * sizeof(uint32_t)))
            return -EFAULT;
        upload->size += row;
    }
    return 0;
}

static uint32_t level_size(uint32_t size, uint32_t level) /* width or height */
{
    return size >> level > 0 ? size >> level : 1;
}

static void delete_texture(struct gpu_context *context, struct texture *texture)
{
    if (is_alive(context))
        radeon_free(context->card, texture->address);
    texture->address = 0;
}

static int set_texture(struct gpu_context *context, unsigned number,
                       const struct gpu_texture *source)
{
    struct texture *texture = &context->textures[number];
    delete_texture(context, texture);
    if (!is_alive(context))
        return -EIO;
    if (!source)
        return 0;

    /* The levels follow each other directly. */
    uint64_t size = 0, first_size = 0;
    for (uint32_t i = 0; i < source->level_count; i++) {
        size += (uint64_t)row_size(context->card, level_size(source->width, i)) *
                level_size(source->height, i) * sizeof(uint32_t);
        if (i == 0)
            first_size = size;
    }
    texture->address = radeon_allocate(context->card, size);
    if (!texture->address)
        return -ENOMEM;
    texture->others = texture->address + (source->level_count > 1 ? first_size : 0);
    texture->width = source->width;
    texture->height = source->height;
    texture->level_count = source->level_count;

    if (!source->levels[0] && source->level_count == 1)
        return 0;

    struct upload upload = { context->card, texture->address, 0 };
    int error = 0;
    for (uint32_t i = 0; i < source->level_count && !error; i++)
        error = upload_level(&upload, (uint64_t)source->levels[i], level_size(source->width, i),
                             level_size(source->height, i));
    if (!error && !finish_piece(&upload))
        error = -EIO;
    if (error)
        delete_texture(context, texture);
    return error;
}

static int update_texture(struct gpu_context *context, unsigned number,
                          const struct gpu_update *update)
{
    struct radeon *card = context->card;
    const struct texture *texture = &context->textures[number];
    if (!is_alive(context))
        return -EIO;
    if (!texture->address || update->x > texture->width || update->y > texture->height ||
        update->width > texture->width - update->x || update->height > texture->height - update->y)
        return -EINVAL;
    const uint32_t size = update->width * (uint32_t)sizeof(uint32_t);
    const uint32_t row = row_size(card, texture->width) * (uint32_t)sizeof(uint32_t);
    const uint32_t rows_at_once = card->staging.size / size;
    for (uint32_t y = 0; y < update->height; y += rows_at_once) {
        uint32_t rows = update->height - y;
        if (rows > rows_at_once)
            rows = rows_at_once;
        if (!radeon_wait(card, card->staging_number))
            return -EIO;
        for (uint32_t i = 0; i < rows; i++) {
            if (!copy_from_user((uint8_t *)card->staging.data + (uint64_t)i * size,
                                (uint64_t)update->colours +
                                    (y + i) * update->row * sizeof(uint32_t), size))
                return -EFAULT;
        }
        const struct radeon_rows part = {
            .target = texture->address + (uint64_t)(update->y + y) * row +
                      update->x * sizeof(uint32_t),
            .source = card->staging.address,
            .target_row = row,
            .source_row = size,
            .size = size,
            .count = rows,
        };
        if (!radeon_copy_rows(card, &part, 1))
            return -EIO;
        card->staging_number = radeon_submit(card);
    }
    return 0;
}

/* The texture that the program for pixels reads, and how it does that. */
static void emit_texture(struct radeon *card, const struct texture *texture,
                         const struct gpu_draw *draw)
{
    /* Between pixels, and between levels, where 0 is for the first level only. */
    static const struct {
        uint8_t pixels, levels;
    } filters[GPU_FILTERS] = {
        [GPU_NEAREST] = { 0, 0 },
        [GPU_LINEAR] = { 1, 0 },
        [GPU_NEAREST_IN_NEAREST_LEVEL] = { 0, 1 },
        [GPU_LINEAR_IN_NEAREST_LEVEL] = { 1, 1 },
        [GPU_NEAREST_BETWEEN_LEVELS] = { 0, 2 },
        [GPU_LINEAR_BETWEEN_LEVELS] = { 1, 2 },
    };
    static const uint32_t wraps[GPU_WRAPS] = {
        [GPU_REPEAT] = TEX_WRAP,
        [GPU_CLAMP] = TEX_CLAMP_LAST_TEXEL,
    };
    uint32_t last_level = texture->level_count - 1;
    RADEON_SET(card, SQ_TEX_RESOURCE_PS,
               TEX_DIM_2D | TEX_ARRAY_MODE(ARRAY_LINEAR_ALIGNED) |
               TEX_PITCH(row_size(card, texture->width) / 8 - 1) | TEX_WIDTH(texture->width - 1),
               TEX_HEIGHT(texture->height - 1) | TEX_FORMAT(FORMAT_8_8_8_8),
               (uint32_t)(texture->address >> 8), (uint32_t)(texture->others >> 8),
               TEX_REQUEST_SIZE(1) | TEX_SELECT(2, 1, 0, 3), /* the lowest byte is blue */
               TEX_LAST_LEVEL(last_level), TEX_VALID | TEX_MAX_ANISO(4));
    RADEON_SET(card, SQ_TEX_SAMPLER_PS,
               CLAMP_X(wraps[draw->wrap_s]) | CLAMP_Y(wraps[draw->wrap_t]) |
               XY_MAG_FILTER((uint32_t)filters[draw->mag_filter].pixels) |
               XY_MIN_FILTER((uint32_t)filters[draw->min_filter].pixels) |
               MIP_FILTER((uint32_t)filters[draw->min_filter].levels),
               MAX_LOD(last_level), SAMPLER_NORMAL);
}

/* --- Triangles ------------------------------------------------------------- */

/* The kernel does not compute with floating point numbers, but passes them on. */
static uint32_t bits(const float *number)
{
    uint32_t result;
    memcpy(&result, number, sizeof(result));
    return result;
}

/* Multiply one by 2 to the power of `exponent`, which only changes that part of it. */
static uint32_t scaled_bits(const float *number, uint32_t exponent)
{
    uint32_t result = bits(number), old = result >> 23 & 0xFF;
    if (old == 0) /* it is 0, or almost */
        return 0;
    return old + exponent < 0xFF ? result + (exponent << 23) : result;
}

static void emit_depth_state(struct radeon *card, const struct gpu_draw *draw)
{
    uint32_t control = 0;
    if (draw->depth_test != GPU_ALWAYS || draw->writes_depth)
        control = Z_ENABLE | ZFUNC(draw->depth_test) | (draw->writes_depth ? Z_WRITE_ENABLE : 0);
    RADEON_SET(card, DB_DEPTH_CONTROL, control);

    bool has_alpha_test = draw->alpha_test != GPU_ALWAYS;
    RADEON_SET(card, SX_ALPHA_TEST_CONTROL,
               has_alpha_test ? ALPHA_FUNC(draw->alpha_test) | ALPHA_TEST_ENABLE : 0);
    RADEON_SET(card, SX_ALPHA_REF, bits(&draw->alpha_reference));
    /* A pixel that fails the alpha test must not change the depth. */
    RADEON_SET(card, DB_SHADER_CONTROL,
               DUAL_EXPORT_ENABLE | (has_alpha_test ? LATE_Z : EARLY_Z_THEN_LATE_Z));

    /* The card counts the slope per 1/16 of a pixel, and in half units. */
    uint32_t slope = scaled_bits(&draw->depth_slope, 4), units = scaled_bits(&draw->depth_units, 1);
    RADEON_SET(card, PA_SU_POLY_OFFSET_FRONT_SCALE, slope, units, slope, units);
    RADEON_SET(card, PA_SU_SC_MODE_CNTL,
               FRONT_AS_TRIANGLES | BACK_AS_TRIANGLES | PROVOKING_VTX_LAST |
               (slope || units ? POLY_OFFSET_FRONT_ENABLE | POLY_OFFSET_BACK_ENABLE : 0));
}

static void emit_colour_state(struct radeon *card, const struct gpu_draw *draw)
{
    bool has_blending = draw->source_factor != GPU_ONE || draw->target_factor != GPU_ZERO;
    /* The numbers of the factors are the same. */
    uint32_t blending = COLOR_SRCBLEND(draw->source_factor) | COLOR_DESTBLEND(draw->target_factor);
    RADEON_SET(card, CB_TARGET_MASK, draw->colour_mask);
    RADEON_SET(card, CB_BLEND0_CONTROL, blending);
    RADEON_SET(card, CB_BLEND_CONTROL, blending);
    RADEON_SET(card, CB_COLOR_CONTROL,
               ROP3_COPY | PER_MRT_BLEND | (has_blending ? TARGET_BLEND_ENABLE : 0) |
               (draw->colour_mask == 0 ? SPECIAL_DISABLE : 0));
}

static void emit_shader_state(struct radeon *card, const struct gpu_context *context,
                              const struct gpu_draw *draw)
{
    RADEON_SET(card, SQ_PGM_START_PS, (uint32_t)(radeon_pixel_shader(card, draw) >> 8));
    RADEON_SET(card, SQ_PGM_RESOURCES_PS, NUM_GPRS(RADEON_SHADER_REGISTERS) | DX10_CLAMP,
               EXPORT_COLORS(1)); /* and SQ_PGM_EXPORTS_PS */
    if (draw->texture >= 0) {
        emit_texture(card, &context->textures[draw->texture], draw);
        RADEON_SET(card, SQ_ALU_CONSTANT_PS + RADEON_TEXTURE_CONSTANT * 16,
                   bits(&draw->texture_constant[0]), bits(&draw->texture_constant[1]),
                   bits(&draw->texture_constant[2]), bits(&draw->texture_constant[3]));
    }
    if (draw->has_fog)
        RADEON_SET(card, SQ_ALU_CONSTANT_PS + RADEON_FOG_COLOUR * 16, bits(&draw->fog_colour[0]),
                   bits(&draw->fog_colour[1]), bits(&draw->fog_colour[2]), 0);
}

#define DRAW_WORDS 128 /* at most, for everything of a draw */

static void emit_state(struct radeon *card, const struct gpu_context *context,
                       const struct gpu_draw *draw)
{
    RADEON_SET(card, PA_SC_VPORT_SCISSOR_0_TL,
               WINDOW_OFFSET_DISABLE | draw->scissor_x | draw->scissor_y << 16,
               (draw->scissor_x + draw->scissor_width) |
               (draw->scissor_y + draw->scissor_height) << 16);
    RADEON_SET(card, PA_CL_VPORT_XSCALE_0, bits(&draw->scale[0]), bits(&draw->offset[0]),
               bits(&draw->scale[1]), bits(&draw->offset[1]), bits(&draw->scale[2]),
               bits(&draw->offset[2]));
    emit_depth_state(card, draw);
    emit_colour_state(card, draw);
    emit_shader_state(card, context, draw);
}

static void emit_triangles(struct radeon *card, uint64_t vertices, uint32_t first, uint32_t count)
{
    uint32_t size = count * (uint32_t)sizeof(struct gpu_vertex);
    vertices += first * sizeof(struct gpu_vertex);
    RADEON_SET(card, SQ_VTX_RESOURCE_VS, (uint32_t)vertices, size - 1,
               VTX_BASE_ADDRESS_HI((uint32_t)(vertices >> 32)) |
               VTX_STRIDE((uint32_t)sizeof(struct gpu_vertex)), 1, 0, 0, VTX_VALID);
    RADEON_EMIT(card, PACKET_INDEX_TYPE, 0);
    RADEON_EMIT(card, PACKET_NUM_INSTANCES, 1);
    RADEON_EMIT(card, PACKET_DRAW_INDEX_AUTO, count, DRAW_AUTO_INDEX);
}

/* What has to come before all drawing. */
static void emit_start(struct radeon *card, const struct gpu_context *context, uint64_t image)
{
    /* Its caches may still have what was in the buffer for vertices before. */
    RADEON_EMIT(card, PACKET_SURFACE_SYNC, TC_ACTION_ENA | VC_ACTION_ENA | SH_ACTION_ENA,
                UINT32_MAX, 0, 10);
    emit_image(card, context, image);
    RADEON_SET(card, SQ_PGM_START_VS, (uint32_t)(radeon_vertex_shader(card) >> 8));
}

/* While the card draws from one buffer for vertices, the other one can be filled. Returns NULL if the
 * card hangs. */
static const struct radeon_buffer *wait_for_vertices(struct radeon *card)
{
    unsigned index = card->next_vertices;
    return radeon_wait(card, card->vertices_numbers[index]) ? &card->vertices[index] : NULL;
}

static void submit_vertices(struct radeon *card)
{
    card->vertices_numbers[card->next_vertices] = radeon_submit(card);
    card->next_vertices = !card->next_vertices;
}

static bool has_textures(const struct gpu_context *context, const struct gpu_draw *draws,
                         unsigned count)
{
    for (unsigned i = 0; i < count; i++) {
        if (draws[i].texture >= 0 && !context->textures[draws[i].texture].address)
            return false;
    }
    return true;
}

static int draw(struct gpu_context *context, const struct gpu_draw *draws, unsigned draw_count,
                uint64_t user_vertices, unsigned vertex_count)
{
    struct radeon *card = context->card;
    if (!is_alive(context))
        return -EIO;
    if (!has_textures(context, draws, draw_count))
        return -EINVAL;

    const struct radeon_buffer *vertices = wait_for_vertices(card);
    if (!vertices)
        return -EIO;
    if (!copy_from_user(vertices->data, user_vertices, vertex_count * sizeof(struct gpu_vertex)))
        return -EFAULT;

    if (!radeon_reserve(card, DRAW_WORDS))
        return -EIO;
    emit_start(card, context, context->colours);
    for (unsigned i = 0; i < draw_count; i++) {
        const struct gpu_draw *next = &draws[i];
        if (next->count == 0 || next->scissor_width == 0 || next->scissor_height == 0)
            continue;
        if (!radeon_reserve(card, DRAW_WORDS))
            return -EIO;
        emit_state(card, context, next);
        emit_triangles(card, vertices->address, next->first, next->count);
    }
    submit_vertices(card);
    return 0;
}

/* --- The screen ------------------------------------------------------------ */

/* A whole number as the bits of a floating point number. It must be below 1 << 24. */
static uint32_t float_bits(uint32_t number)
{
    if (number == 0)
        return 0;
    uint32_t exponent = 31 - (uint32_t)__builtin_clz(number);
    return (127 + exponent) << 23 | (number << (23 - exponent) & 0x7FFFFF);
}

/* Places are divided by this, so that they are between 0 and 1, and multiplied again. */
#define PLACE_SCALE 8192

_Static_assert(GPU_MAX_SIZE <= PLACE_SCALE, "the largest place in an image");

/* Two triangles for each area. The place in the texture is that in the image, in pixels. */
static void fill_areas(uint32_t *words, const struct display_area *areas, unsigned count)
{
    static const uint8_t corners[6][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 }, { 0, 1 }, { 1, 0 }, { 1, 1 } };
    enum {
        POSITION = offsetof(struct gpu_vertex, position) / sizeof(uint32_t),
        TEXTURE = offsetof(struct gpu_vertex, texture) / sizeof(uint32_t),
        WORDS = sizeof(struct gpu_vertex) / sizeof(uint32_t),
    };
    memset(words, 0, count * 6 * sizeof(struct gpu_vertex));
    for (unsigned i = 0; i < count * 6; i++, words += WORDS) {
        const struct display_area *area = &areas[i / 6];
        uint32_t x = (uint32_t)(area->x + corners[i % 6][0] * area->width);
        uint32_t y = (uint32_t)(area->y + corners[i % 6][1] * area->height);
        words[POSITION] = words[TEXTURE] = float_bits(x);
        words[POSITION + 1] = words[TEXTURE + 1] = float_bits(y);
        words[POSITION + 3] = float_bits(PLACE_SCALE);
        words[TEXTURE + 2] = float_bits(1);
    }
}

/* Soften the corners in some areas of an image, which gives another one. */
static int smooth(struct gpu_context *context, const struct display_area *areas, unsigned count)
{
    struct radeon *card = context->card;
    if (!context->smoothed)
        context->smoothed = radeon_allocate(card, image_size(context));
    if (!context->smoothed)
        return -ENOMEM;
    const struct radeon_buffer *vertices = wait_for_vertices(card);
    if (!vertices)
        return -EIO;
    fill_areas(vertices->data, areas, count);
    if (!radeon_reserve(card, 2 * DRAW_WORDS + RADEON_FLUSH_WORDS))
        return -EIO;

    /* The constants here are not computed with, either. */
    struct gpu_draw draw = {
        .scale = { PLACE_SCALE, PLACE_SCALE, 0 },
        .scissor_width = context->width,
        .scissor_height = context->height,
        .texture = -1,
        .min_filter = GPU_NEAREST,
        .mag_filter = GPU_NEAREST,
        .wrap_s = GPU_CLAMP,
        .wrap_t = GPU_CLAMP,
        .alpha_test = GPU_ALWAYS,
        .depth_test = GPU_ALWAYS,
        .source_factor = GPU_ONE,
        .target_factor = GPU_ZERO,
        .colour_mask = 0xF,
    };
    const struct texture image = { context->colours, context->colours, context->width,
                                   context->height, 1 };
    radeon_emit_flush(card);
    emit_start(card, context, context->smoothed);
    emit_state(card, context, &draw);
    /* Another program than it has chosen. */
    RADEON_SET(card, SQ_PGM_START_PS, (uint32_t)(radeon_smooth_shader(card) >> 8));
    RADEON_SET(card, SQ_PGM_RESOURCES_PS, NUM_GPRS(RADEON_SMOOTH_REGISTERS) | DX10_CLAMP);
    emit_texture(card, &image, &draw);
    radeon_emit_registers(card, SQ_ALU_CONSTANT_PS, radeon_smooth_constants[0],
                          sizeof(radeon_smooth_constants) / sizeof(uint32_t));
    emit_triangles(card, vertices->address, 0, count * 6);
    submit_vertices(card);
    return 0;
}

static int show(struct gpu_context *context, const struct screen_picture *screen,
                const struct display_area *areas, unsigned count, bool is_smooth)
{
    struct radeon *card = context->card;
    struct radeon_rows parts[GPU_MAX_AREAS];
    uint64_t picture = radeon_find_picture(card, screen);
    if (!picture)
        return -ENODEV;
    if (!is_alive(context))
        return -EIO;
    int error = is_smooth ? smooth(context, areas, count) : 0;
    if (error)
        return error;
    const uint32_t row = row_size(card, context->width) * (uint32_t)sizeof(uint32_t);
    for (unsigned i = 0; i < count; i++) {
        uint64_t x = (uint64_t)areas[i].x * sizeof(uint32_t), y = (uint64_t)areas[i].y;
        parts[i] = (struct radeon_rows){
            .target = picture + y * screen->pitch + x,
            .source = (is_smooth ? context->smoothed : context->colours) + y * row + x,
            .target_row = (uint32_t)screen->pitch,
            .source_row = row,
            .size = (uint32_t)areas[i].width * (uint32_t)sizeof(uint32_t),
            .count = (uint32_t)areas[i].height,
        };
    }
    return radeon_copy_rows(card, parts, count) && radeon_submit(card) ? 0 : -EIO;
}

static void finish(struct gpu_card *gpu_card)
{
    struct radeon *card = (struct radeon *)gpu_card;
    if (card->state == RADEON_RUNNING)
        radeon_wait(card, card->last_number);
}

static bool is_busy(const struct gpu_card *gpu_card)
{
    return radeon_is_busy((const struct radeon *)gpu_card);
}

/* --------------------------------------------------------------------------- */

static void close(struct gpu_context *context)
{
    free_image(context);
    for (unsigned i = 0; i < GPU_MAX_TEXTURES; i++) {
        if (context->textures[i].address)
            delete_texture(context, &context->textures[i]);
    }
    kfree(context);
}

static int open(struct gpu_card *gpu_card, struct gpu_context **result)
{
    struct radeon *card = (struct radeon *)gpu_card;
    if (!radeon_start(card))
        return -EIO;
    struct gpu_context *context = kmalloc(sizeof(*context));
    if (!context)
        return -ENOMEM;
    memset(context, 0, sizeof(*context));
    context->card = card;
    context->starts = card->starts;
    *result = context;
    return 0;
}

static void describe(struct gpu_card *gpu_card, struct gpu_info *info)
{
    const struct radeon *card = (const struct radeon *)gpu_card;
    size_t length = strlen(card->name);
    if (length > sizeof(info->name) - 1)
        length = sizeof(info->name) - 1;
    memcpy(info->name, card->name, length);
    info->memory = card->memory_size;
    struct screen_picture screen;
    info->has_screen = screen_get_picture(&screen) && radeon_find_picture(card, &screen);
}

const struct gpu_operations radeon_operations = {
    .open = open,
    .describe = describe,
    .close = close,
    .resize = resize,
    .set_texture = set_texture,
    .draw = draw,
    .read = read_image,
    .update_texture = update_texture,
    .show = show,
    .finish = finish,
    .is_busy = is_busy,
};
