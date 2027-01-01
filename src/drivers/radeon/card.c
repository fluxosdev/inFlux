#include <stddef.h>

#include "arch/x86_64/cpu.h"
#include "drivers/radeon/radeon.h"
#include "drivers/radeon/registers.h"
#include "lib/kprintf.h"
#include "mm/vmm.h"
#include "proc/thread.h"

#define CLASS_VGA           0x0300
#define CLASS_OTHER_DISPLAY 0x0380 /* for cards that are not the first one */
#define VENDOR_AMD          0x1002

/* Which base address is what. */
#define WINDOW    0
#define REGISTERS 2

#define REGISTERS_SIZE 0x10000

/* A card that has had to be reset this often is not used any more. */
#define MAX_HANGS 3

/* What this chip has. */
#define MAX_SHADER_PIPES 8 /* of which some are marked as inactive */
#define TILE_PIPES       8
#define BACKENDS         4

static const struct {
    uint16_t id;
    const char *name;
} known_cards[] = {
    { 0x9440, "Radeon HD 4870" },
    { 0x9441, "Radeon HD 4870 X2" },
    { 0x9442, "Radeon HD 4850" },
    { 0x9443, "Radeon HD 4850 X2" },
    { 0x9444, "FirePro V8750" },
    { 0x9446, "FirePro V7760" },
    { 0x944A, "Mobility Radeon HD 4850" },
    { 0x944B, "Mobility Radeon HD 4850 X2" },
    { 0x944C, "Radeon HD 4830" },
    { 0x944E, "Radeon HD 4710" },
    { 0x9450, "FireStream 9270" },
    { 0x9452, "FireStream 9250" },
    { 0x9456, "FirePro V8700" },
    { 0x945A, "Mobility Radeon HD 4870" },
    { 0x9460, "Radeon HD 4890" },
    { 0x9462, "Radeon HD 4860" },
    { 0x946A, "FirePro M7750" },
};

static struct radeon the_card; /* the first one, see gpu_register() */

/* --- Registers ------------------------------------------------------------- */

uint32_t radeon_read(const struct radeon *card, uint32_t address)
{
    if (address < REGISTERS_SIZE)
        return card->registers[address / 4];
    card->registers[INDEX / 4] = address;
    return card->registers[DATA / 4];
}

void radeon_write(const struct radeon *card, uint32_t address, uint32_t value)
{
    if (address < REGISTERS_SIZE) {
        card->registers[address / 4] = value;
    } else {
        card->registers[INDEX / 4] = address;
        card->registers[DATA / 4] = value;
    }
}

static void set_bits(const struct radeon *card, uint32_t address, uint32_t bits)
{
    radeon_write(card, address, radeon_read(card, address) | bits);
}

static void clear_bits(const struct radeon *card, uint32_t address, uint32_t bits)
{
    radeon_write(card, address, radeon_read(card, address) & ~bits);
}

void radeon_pause(unsigned milliseconds)
{
    thread_pause(milliseconds);
}

/* --- Setting up the chip --------------------------------------------------- */

/* Values that AMD recommends for this chip. Some are for registers that it does not describe. */
static const struct {
    uint32_t address, value;
} recommended[] = {
    { 0x8D00, 0x0E0E0074 }, { 0x8D04, 0x013A2B34 }, { 0x240C, 0x00000380 },
    { 0x733C, 0x00000002 }, { 0x7300, 0x001000F0 }, { 0x562C, 0 },
    { SX_DEBUG_1, 0x0FFFC40F },
    { TA_CNTL_AUX, DISABLE_CUBE_ANISO },
};

static void set_recommended(struct radeon *card)
{
    for (unsigned i = 0; i < sizeof(recommended) / sizeof(recommended[0]); i++)
        radeon_write(card, recommended[i].address, recommended[i].value);
    clear_bits(card, 0x2650, 1u << 18);
    clear_bits(card, 0x20BC, 1u << 18);
    set_bits(card, 0x9698, 3u << 27);
}

static unsigned count_bits(uint32_t value)
{
    unsigned count = 0;
    for (; value != 0; value &= value - 1)
        count++;
    return count;
}

/* Colours and depths are taken care of by several units, called backends, some of which may be
 * switched off. Assign one to each of the parts that memory is divided into. */
static uint32_t assign_backends(const struct radeon *card)
{
    const uint32_t all = (1u << BACKENDS) - 1;
    uint32_t disabled = DISABLED_BACKENDS(radeon_read(card, CC_RB_BACKEND_DISABLE)) & all;
    if (disabled == all)
        disabled = 0;
    unsigned count = BACKENDS - count_bits(disabled);
    unsigned remaining = TILE_PIPES % count;
    uint32_t map = 0;
    for (unsigned backend = BACKENDS; backend-- > 0;) {
        if (disabled >> backend & 1)
            continue;
        unsigned parts = TILE_PIPES / count;
        if (remaining > 0) {
            parts++;
            remaining--;
        }
        for (; parts > 0; parts--)
            map = map << 2 | backend;
    }
    return map;
}

/* How the tiles of an image are distributed over the memory. */
static void set_up_tiling(struct radeon *card)
{
    uint32_t memory = radeon_read(card, MC_ARB_RAMCFG);
    uint32_t rows = RAMCFG_ROWS(memory) > 3 ? 3 : RAMCFG_ROWS(memory);
    uint32_t group = RAMCFG_BURST_LENGTH(memory);
    uint32_t tiling = PIPE_TILING(3) | BANK_TILING(1) | GROUP_SIZE(group) | ROW_TILING(rows) |
                      SAMPLE_SPLIT(rows) | BANK_SWAPS(1);
    card->group_size = 256u << group;
    radeon_write(card, GB_TILING_CONFIG, tiling | BACKEND_MAP(assign_backends(card)));
    /* Everything else that accesses memory has to know as well. */
    radeon_write(card, DCP_TILING_CONFIG, tiling);
    radeon_write(card, HDP_TILING_CONFIG, tiling);
    radeon_write(card, DMA_TILING_CONFIG, tiling);
    radeon_write(card, DMA_TILING_CONFIG2, tiling);
}

/* Divide the resources of the units that run programs. There are only programs for pixels
 * and vertices. */
static void set_up_shaders(struct radeon *card)
{
    uint32_t inactive = INACTIVE_PIPES(radeon_read(card, CC_GC_SHADER_PIPE_CONFIG));
    uint32_t pipes = MAX_SHADER_PIPES - count_bits(inactive);
    radeon_write(card, SPI_CONFIG_CNTL, pipes == 1 ? DISABLE_INTERP_1 : 0);
    radeon_write(card, VGT_OUT_DEALLOC_CNTL, pipes * 4);
    radeon_write(card, VGT_VERTEX_REUSE_BLOCK_CNTL, pipes * 4 - 2);

    radeon_write(card, CGTS_SYS_TCC_DISABLE, 0);
    radeon_write(card, CGTS_TCC_DISABLE, 0);
    radeon_write(card, CGTS_USER_SYS_TCC_DISABLE, 0);
    radeon_write(card, CGTS_USER_TCC_DISABLE, 0);

    radeon_write(card, SQ_MS_FIFO_SIZES, 32 | 1 << 8 | 0xE0 << 16 | 8 << 24);
    radeon_write(card, SQ_CONFIG, VC_ENABLE | DX9_CONSTS | ALU_INST_PREFER_VECTOR | VS_PRIO(1) |
                                  GS_PRIO(2) | ES_PRIO(3u));
    /* For pixels and vertices each: registers, threads, and room for nested branches. */
    radeon_write(card, SQ_GPR_RESOURCE_MGMT_1, 192 | 56 << 16 | 4 << 28);
    radeon_write(card, SQ_GPR_RESOURCE_MGMT_2, 0);
    radeon_write(card, SQ_THREAD_RESOURCE_MGMT, 188 | 60 << 8);
    radeon_write(card, SQ_STACK_RESOURCE_MGMT_1, 256 | 256 << 16);
    radeon_write(card, SQ_STACK_RESOURCE_MGMT_2, 0);
    for (uint32_t i = 0; i < 8; i++)
        radeon_write(card, SQ_DYN_GPR_SIZE_SIMD_AB_0 + i * 4, 0x98989898);
}

/* The sizes of queues, how long to wait for more, and the like. */
static void set_up_queues(struct radeon *card)
{
    radeon_write(card, GRBM_CNTL, GRBM_READ_TIMEOUT(0xFF));
    radeon_write(card, CP_QUEUE_THRESHOLDS, ROQ_IB1_START(0x16) | ROQ_IB2_START(0x2B));
    radeon_write(card, CP_MEQ_THRESHOLDS, 0x30);
    radeon_write(card, CP_PERFMON_CNTL, 0);

    set_bits(card, SX_DEBUG_1, ENABLE_NEW_SMX_ADDRESS);
    radeon_write(card, SX_EXPORT_BUFFER_SIZES, 31 | 3 << 8 | 27 << 16);
    uint32_t cache = radeon_read(card, SMX_DC_CTL0) & ~CACHE_DEPTH(0x1FFu);
    radeon_write(card, SMX_DC_CTL0, cache | CACHE_DEPTH(7 * 64 - 1));
    radeon_write(card, SMX_EVENT_CTL,
                 ES_FLUSH_CTL(4) | GS_FLUSH_CTL(4) | ACK_FLUSH_CTL(3) | SYNC_FLUSH_CTL);
    set_bits(card, DB_DEBUG3, DB_CLK_OFF_DELAY(0x1F));

    radeon_write(card, PA_SC_FIFO_SIZE, 0xF9 | 0x30 << 12 | 0x130 << 20);
    radeon_write(card, PA_SC_MULTI_CHIP_CNTL, 0);
    radeon_write(card, PA_SC_FORCE_EOV_MAX_CNTS, 4095 | 255 << 16);
    radeon_write(card, PA_SC_LINE_STIPPLE_STATE, 0);
    radeon_write(card, PA_CL_ENHANCE, CLIP_VTX_REORDER_ENA | NUM_CLIP_SEQ(3));
    radeon_write(card, SPI_CONFIG_CNTL_1, VTX_DONE_DELAY(4));

    radeon_write(card, VGT_NUM_INSTANCES, 1);
    radeon_write(card, VGT_CACHE_INVALIDATION, VC_AND_TC | AUTO_INVLD_EN(ES_AND_GS_AUTO));
    radeon_write(card, VGT_ES_PER_GS, 128);
    radeon_write(card, VGT_GS_PER_ES, 256);
    radeon_write(card, VGT_GS_PER_VS, 2);
    radeon_write(card, VGT_GS_VERTEX_REUSE, 16);

    radeon_write(card, TCP_CNTL, 0);
    radeon_write(card, HDP_HOST_PATH_CNTL, radeon_read(card, HDP_HOST_PATH_CNTL));
}

/* --- When it hangs --------------------------------------------------------- */

/* What tells most about it. AMD's register reference describes the bits. */
static const struct {
    const char *name;
    uint32_t address;
} status_registers[] = {
    { "GRBM_STATUS", GRBM_STATUS },
    { "GRBM_STATUS2", GRBM_STATUS2 },
    { "SRBM_STATUS", SRBM_STATUS },
    { "CP_STALLED_STAT1", CP_STALLED_STAT1 },
    { "CP_STALLED_STAT2", CP_STALLED_STAT2 },
    { "CP_BUSY_STAT", CP_BUSY_STAT },
    { "CP_STAT", CP_STAT },
};

void radeon_give_up(struct radeon *card, const char *what)
{
    kprintf("radeon: %s, command %u of %u\n", what, radeon_read(card, CP_RB_RPTR),
            card->write_index);
    for (unsigned i = 0; i < sizeof(status_registers) / sizeof(status_registers[0]); i++)
        kprintf("radeon: %s is %08x\n", status_registers[i].name,
                radeon_read(card, status_registers[i].address));
    card->hangs++;
    card->state = card->hangs < MAX_HANGS ? RADEON_HANGING : RADEON_BROKEN;
    if (card->state == RADEON_BROKEN)
        kprintf("radeon: this happens too often, so it is not used any more\n");
}

static void pulse(struct radeon *card, uint32_t address, uint32_t bits)
{
    set_bits(card, address, bits);
    radeon_read(card, address);
    radeon_pause(1);
    clear_bits(card, address, bits);
    radeon_read(card, address);
}

/* Reset everything that draws. The parts that show the picture and access memory go on. */
static void reset(struct radeon *card)
{
    radeon_write(card, CP_ME_CNTL, CP_ME_HALT | CP_PFP_HALT);
    radeon_pause(50);
    pulse(card, GRBM_SOFT_RESET, RESET_CP | RESET_CB | RESET_DB | RESET_PA | RESET_SC | RESET_SPI |
                                 RESET_SH | RESET_SX | RESET_TC | RESET_TA | RESET_VC | RESET_VGT);
    pulse(card, SRBM_SOFT_RESET, RESET_GRBM);
    radeon_pause(1);
}

/* --- Starting -------------------------------------------------------------- */

static const char *start(struct radeon *card)
{
    if (card->state == RADEON_HANGING) {
        reset(card);
    } else {
        pci_wake(&card->function);
        pci_respect_caches(&card->function);
        pci_enable(&card->function, PCI_COMMAND_MEMORY | PCI_COMMAND_BUS_MASTER |
                                    PCI_COMMAND_NO_INTERRUPTS);
    }
    set_recommended(card);
    const char *problem = radeon_start_memory(card);
    if (problem)
        return problem;
    set_up_tiling(card);
    set_up_shaders(card);
    set_up_queues(card);
    problem = radeon_start_commands(card);
    if (!problem)
        problem = radeon_load_shaders(card);
    if (!problem)
        problem = radeon_start_drawing(card);
    return problem;
}

bool radeon_start(struct radeon *card)
{
    if (card->state == RADEON_RUNNING || card->state == RADEON_BROKEN)
        return card->state == RADEON_RUNNING;
    const char *problem = start(card);
    card->starts++;
    if (problem) {
        kprintf("radeon: not using it, as %s\n", problem);
        radeon_write(card, CP_ME_CNTL, CP_ME_HALT | CP_PFP_HALT);
        card->state = RADEON_BROKEN;
        return false;
    }
    kprintf("radeon: started, with groups of %u bytes\n", card->group_size);
    return true;
}

/* Returns NULL, or why the card cannot be used. This changes nothing on it. */
static const char *look_at(struct radeon *card)
{
    const struct pci_function *function = &card->function;
    if (!(pci_read(function, PCI_COMMAND) & PCI_COMMAND_MEMORY))
        return "the firmware has not started it";
    /* Finding out the sizes switches the card off for a moment, and the screen may be there. */
    uint64_t flags = interrupts_save(), size;
    card->window_address = pci_memory_address(function, WINDOW, &card->window_size);
    uint64_t address = pci_memory_address(function, REGISTERS, &size);
    interrupts_restore(flags);
    if (!card->window_address || !address || size < REGISTERS_SIZE)
        return "the firmware has not assigned addresses to it";
    card->registers = vmm_map_device(address, REGISTERS_SIZE);
    if (!card->registers)
        return "memory is exhausted";
    return radeon_look_at_memory(card);
}

static void check_function(const struct pci_function *function)
{
    uint32_t id = pci_read(function, PCI_ID);
    struct radeon *card = &the_card;
    if ((id & 0xFFFF) != VENDOR_AMD || card->name)
        return;
    for (unsigned i = 0; i < sizeof(known_cards) / sizeof(known_cards[0]); i++) {
        if (known_cards[i].id == id >> 16)
            card->name = known_cards[i].name;
    }
    if (!card->name)
        return;
    kprintf("radeon: %s at PCI %02x:%02x.%u\n", card->name, function->bus, function->device,
            function->number);
    card->function = *function;
    const char *problem = look_at(card);
    if (problem) {
        kprintf("radeon: ignoring it, as %s\n", problem);
        card->name = NULL; /* there may be another one */
        return;
    }
    kprintf("radeon: %lu MiB of memory, of which %lu MiB are free\n", card->memory_size >> 20,
            (card->own_end - card->own_start) >> 20);
    card->card.operations = &radeon_operations;
    gpu_register(&card->card);
}

void radeon_init(void)
{
    pci_find(CLASS_VGA, check_function);
    pci_find(CLASS_OTHER_DISPLAY, check_function);
}
