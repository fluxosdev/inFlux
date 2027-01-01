#include <stddef.h>

#include "abi/errno.h"
#include "arch/x86_64/cpu.h"
#include "arch/x86_64/pci.h"
#include "arch/x86_64/timer.h"
#include "drivers/hda/hda.h"
#include "drivers/sound.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "mm/memory.h"
#include "mm/pmm.h"
#include "mm/vmm.h"
#include "proc/thread.h"

/*
 * The controller. Commands and answers go through two rings in memory. We send one command at a time
 * and wait for its answer. For samples, it has several engines that each go through a list of
 * pieces of memory again and again, and we use the first one that is for playing.
 *
 * Not all controllers look into the caches of the processor when they access memory, depending on how
 * the firmware has set them up, and there is a different way for each maker to change that. So
 * everything that it reads or writes is always flushed from the caches.
 */

/* --- Registers ------------------------------------------------------------- */

struct engine {
    uint32_t control; /* and, in the upper 8 bits, a status that is cleared by writing it */
    uint32_t position;
    uint32_t size; /* of all pieces together */
    uint16_t last_piece;
    uint16_t reserved1;
    uint16_t fifo_size;
    uint16_t format;
    uint32_t reserved2;
    uint32_t pieces, pieces_high; /* physical address of the list */
};

struct registers {
    uint16_t capabilities;
    uint8_t version_minor, version_major;
    uint16_t output_limit, input_limit;
    uint32_t control;
    uint16_t wake_enable;
    uint16_t codecs; /* a bit for each codec that has reported since the reset */
    uint8_t reserved1[16];
    uint32_t interrupt_control, interrupt_status;
    uint8_t reserved2[24];
    uint32_t commands, commands_high; /* physical addresses */
    uint16_t last_command;            /* the last one that we have written */
    uint16_t last_command_read;       /* the last one that the controller has read */
    uint8_t commands_control, commands_status, commands_size, reserved3;
    uint32_t answers, answers_high;
    uint16_t last_answer;
    uint16_t answers_per_interrupt;
    uint8_t answers_control, answers_status, answers_size, reserved4;
    uint8_t reserved5[32];
    struct engine engines[];
};

_Static_assert(sizeof(struct engine) == 0x20, "HDA engine layout");
_Static_assert(offsetof(struct registers, interrupt_control) == 0x20 &&
               offsetof(struct registers, commands) == 0x40 &&
               offsetof(struct registers, answers) == 0x50 &&
               offsetof(struct registers, engines) == 0x80, "HDA register layout");

/* In the capabilities, the numbers of engines for output, input, and those that can be either. */
#define OUTPUT_ENGINES(capabilities) ((capabilities) >> 12 & 0xF)
#define INPUT_ENGINES(capabilities)  ((capabilities) >> 8 & 0xF)
#define OTHER_ENGINES(capabilities)  ((capabilities) >> 3 & 0x1F)
#define CAPABILITY_64_BIT            0x0001u /* can access memory above 4 GiB */

#define CONTROL_RUNNING 0x1u /* else it is in reset, together with the codecs */

/* Of the rings. */
#define RING_RUNNING     0x02u
#define RING_INTERRUPTS  0x01u
#define RING_256_ENTRIES 0x02u
#define RING_RESET       0x8000u /* in the last command read and the last answer */
#define ANSWERS_ARRIVED  0x05u   /* in the status, with the bit for having lost some */

/* Of an engine. */
#define ENGINE_RESET        0x00000001u
#define ENGINE_RUNNING      0x00000002u
#define ENGINE_OUTPUT       0x00080000u /* for those that can be either */
#define ENGINE_STREAM_SHIFT 20

/* --- Structures in memory -------------------------------------------------- */

#define RING_ENTRIES 256

struct piece {
    uint64_t address;
    uint32_t size;
    uint32_t flags;
};

struct answer {
    uint32_t value;
    uint32_t source; /* the codec, and whether it is an answer at all */
};

#define SOURCE_CODEC       0x0Fu
#define SOURCE_UNSOLICITED 0x10u

struct shared_memory {
    uint32_t commands[RING_ENTRIES];
    struct piece pieces[SOUND_PIECES] __attribute__((aligned(128)));
    struct answer answers[RING_ENTRIES] __attribute__((aligned(2048)));
};

_Static_assert(sizeof(struct shared_memory) == PAGE_SIZE, "it has to fit into a page frame");

/* --------------------------------------------------------------------------- */

/* Of a PCI device. Intel's own ones say that they are the second if they can also be used in another
 * way, for which they need a program that we do not have. */
#define CLASS_HDA   0x0403
#define CLASS_AUDIO 0x0401

#define VENDOR_INTEL            0x8086
#define INTEL_TRAFFIC_CLASS     0x44 /* in the configuration space */
#define INTEL_TRAFFIC_CLASS_ALL 0x07u
#define BASE_ADDRESS_IO         0x01u

#define MAX_CODECS 15
#define STREAM     1 /* the number that our samples have on the link */

/* In milliseconds. */
#define RESET_TIMEOUT  100
#define RESET_TIME     1
#define CODEC_TIMEOUT  50 /* for the first codec to report after a reset */
#define CODEC_TIME     5  /* for the others after that */
#define RING_TIMEOUT   2
#define ENGINE_TIMEOUT 10
#define ANSWER_TIMEOUT 500
#define ANSWER_TIME    2 /* what it usually takes at most */

struct hda_controller {
    struct sound_card card; /* must come first */
    volatile struct registers *registers;
    volatile struct engine *engine;
    bool is_either; /* the engine can also be for recording */
    struct pci_function function;
    uint64_t frame; /* the shared memory, by its physical address */
    struct shared_memory *memory;
    uint8_t last_command, last_answer;
    uint16_t silent; /* a bit for each codec that did not answer */
    struct hda_codec *codec;
};

static bool found; /* a controller that can play sound */

/* Wait until some bits of a register have a value. Returns false if that takes too long. */
static bool wait_for(const volatile uint32_t *location, uint32_t mask, uint32_t value,
                     uint64_t timeout)
{
    uint64_t deadline = timer_ticks_after(timeout);
    while ((*location & mask) != value) {
        if (timer_ticks() >= deadline)
            return false;
        thread_pause(1);
    }
    return true;
}

/* --- Commands -------------------------------------------------------------- */

static void start_rings(struct hda_controller *controller)
{
    volatile struct registers *registers = controller->registers;
    uint64_t commands = controller->frame + offsetof(struct shared_memory, commands);
    uint64_t answers = controller->frame + offsetof(struct shared_memory, answers);

    registers->commands = (uint32_t)commands;
    registers->commands_high = (uint32_t)(commands >> 32);
    registers->commands_size = RING_256_ENTRIES;
    registers->last_command = 0;
    /* The bit is supposed to appear before it is taken back, but on some it never does. */
    registers->last_command_read = RING_RESET;
    uint64_t deadline = timer_ticks_after(RING_TIMEOUT);
    while (!(registers->last_command_read & RING_RESET) && timer_ticks() < deadline)
        cpu_relax();
    registers->last_command_read = 0;
    deadline = timer_ticks_after(RING_TIMEOUT);
    while (registers->last_command_read & RING_RESET && timer_ticks() < deadline)
        cpu_relax();
    registers->commands_control = RING_RUNNING;

    /* The controller only goes on after a number of answers when we have confirmed its interrupt, so
     * that has to be switched on, although it does not get any further than to the status. */
    registers->answers = (uint32_t)answers;
    registers->answers_high = (uint32_t)(answers >> 32);
    registers->answers_size = RING_256_ENTRIES;
    registers->last_answer = RING_RESET;
    registers->answers_per_interrupt = 1;
    registers->answers_control = RING_RUNNING | RING_INTERRUPTS;
}

uint32_t hda_command(struct hda_controller *controller, unsigned codec, uint32_t command)
{
    if (!hda_answers(controller, codec))
        return 0;
    volatile struct registers *registers = controller->registers;
    uint32_t *place = &controller->memory->commands[++controller->last_command];
    *place = codec << 28 | command;
    cache_flush(place, sizeof(*place));
    registers->last_command = controller->last_command;

    uint64_t usual = timer_ticks_after(ANSWER_TIME), deadline = timer_ticks_after(ANSWER_TIMEOUT);
    while (timer_ticks() < deadline) {
        if ((uint8_t)registers->last_answer == controller->last_answer) {
            if (timer_ticks() < usual)
                cpu_relax();
            else
                thread_pause(1);
            continue;
        }
        const struct answer *next = &controller->memory->answers[++controller->last_answer];
        cache_flush(next, sizeof(*next));
        struct answer answer = *next;
        registers->answers_status = ANSWERS_ARRIVED;
        if ((answer.source & (SOURCE_CODEC | SOURCE_UNSOLICITED)) == codec)
            return answer.value;
    }
    controller->silent |= (uint16_t)(1u << codec);
    kprintf("hda: codec %u does not answer to %07x\n", codec, command);
    return 0;
}

bool hda_answers(const struct hda_controller *controller, unsigned codec)
{
    return !(controller->silent & 1u << codec);
}

/* --- Playing --------------------------------------------------------------- */

static void stop_engine(struct hda_controller *controller)
{
    volatile struct engine *engine = controller->engine;
    engine->control &= ~ENGINE_RUNNING;
    wait_for(&engine->control, ENGINE_RUNNING, 0, ENGINE_TIMEOUT);
}

static int prepare(struct sound_card *card, unsigned rate)
{
    struct hda_controller *controller = (struct hda_controller *)card;
    volatile struct engine *engine = controller->engine;
    int format = hda_codec_format(controller->codec, rate);
    if (format < 0)
        return format;

    stop_engine(controller);
    engine->control |= ENGINE_RESET;
    wait_for(&engine->control, ENGINE_RESET, ENGINE_RESET, RING_TIMEOUT); /* as with the rings */
    engine->control = 0;
    if (!wait_for(&engine->control, ENGINE_RESET, 0, ENGINE_TIMEOUT))
        return -EIO;

    uint64_t pieces = controller->frame + offsetof(struct shared_memory, pieces);
    engine->control = STREAM << ENGINE_STREAM_SHIFT | (controller->is_either ? ENGINE_OUTPUT : 0);
    engine->size = SOUND_PIECES * PAGE_SIZE;
    engine->last_piece = SOUND_PIECES - 1;
    engine->format = (uint16_t)format;
    engine->pieces = (uint32_t)pieces;
    engine->pieces_high = (uint32_t)(pieces >> 32);

    hda_codec_connect(controller->codec, format, STREAM);
    hda_codec_look(controller->codec);
    return controller->silent ? -EIO : 0;
}

static void start(struct sound_card *card)
{
    ((struct hda_controller *)card)->engine->control |= ENGINE_RUNNING;
}

static uint32_t get_position(struct sound_card *card)
{
    return ((struct hda_controller *)card)->engine->position;
}

static void stop(struct sound_card *card)
{
    struct hda_controller *controller = (struct hda_controller *)card;
    stop_engine(controller);
    hda_codec_disconnect(controller->codec);
}

static void look(struct sound_card *card)
{
    hda_codec_look(((struct hda_controller *)card)->codec);
}

static void describe(struct sound_card *card, struct sound_info *info)
{
    hda_codec_describe(((struct hda_controller *)card)->codec, info);
}

static const struct sound_operations operations = {
    .prepare = prepare,
    .start = start,
    .position = get_position,
    .stop = stop,
    .look = look,
    .describe = describe,
};

/* --- Detection ------------------------------------------------------------- */

/* Reset the controller and the codecs. Returns a bit for each codec that there is. */
static uint16_t reset(struct hda_controller *controller)
{
    volatile struct registers *registers = controller->registers;
    registers->control &= ~CONTROL_RUNNING;
    if (!wait_for(&registers->control, CONTROL_RUNNING, 0, RESET_TIMEOUT))
        return 0;
    thread_pause(RESET_TIME);
    registers->control |= CONTROL_RUNNING;
    if (!wait_for(&registers->control, CONTROL_RUNNING, CONTROL_RUNNING, RESET_TIMEOUT))
        return 0;
    registers->interrupt_control = 0;
    uint64_t deadline = timer_ticks_after(CODEC_TIMEOUT);
    while (!registers->codecs && timer_ticks() < deadline)
        thread_pause(1);
    thread_pause(CODEC_TIME);
    return registers->codecs;
}

/* Find an engine for playing. Those for recording come first, and those that can be either last. */
static bool choose_engine(struct hda_controller *controller)
{
    volatile struct registers *registers = controller->registers;
    uint16_t capabilities = registers->capabilities;
    controller->is_either = OUTPUT_ENGINES(capabilities) == 0;
    controller->engine = &registers->engines[INPUT_ENGINES(capabilities)];
    return !controller->is_either || OTHER_ENGINES(capabilities) > 0;
}

static bool allocate_frame(const struct hda_controller *controller, uint64_t *frame)
{
    *frame = pmm_alloc();
    return *frame && (*frame <= UINT32_MAX ||
                      controller->registers->capabilities & CAPABILITY_64_BIT);
}

static void free_frame(uint64_t frame)
{
    if (frame)
        pmm_free(frame);
}

/* Get the memory for the samples, and make the list of it. */
static bool allocate_pieces(struct hda_controller *controller)
{
    struct piece *pieces = controller->memory->pieces;
    for (unsigned i = 0; i < SOUND_PIECES; i++) {
        if (!allocate_frame(controller, &controller->card.pieces[i]))
            return false;
        pieces[i] = (struct piece){ .address = controller->card.pieces[i], .size = PAGE_SIZE };
    }
    cache_flush(pieces, sizeof(controller->memory->pieces));
    return true;
}

/* Returns NULL, or why the controller cannot be used. */
static const char *set_up(struct hda_controller *controller)
{
    const struct pci_function *function = &controller->function;
    pci_wake(function);
    pci_respect_caches(function);
    uint64_t size, address = pci_memory_address(function, 0, &size);
    if (!address)
        return "the firmware has not set it up";
    controller->registers = vmm_map_device(address, size < PAGE_SIZE ? size : PAGE_SIZE);
    if (!controller->registers)
        return "memory is exhausted";

    /* The firmware may have left something behind that causes interrupts, or accesses memory. */
    uint64_t flags = interrupts_save();
    pci_enable(function, PCI_COMMAND_MEMORY);
    controller->registers->interrupt_control = 0;
    unsigned version = controller->registers->version_major; /* this waits until it has arrived */
    interrupts_restore(flags);
    if (version != 1)
        return "it is of an unknown kind";
    if (!choose_engine(controller))
        return "it cannot play sound";
    uint16_t codecs = reset(controller);
    if (!codecs)
        return "it has no codecs";

    /* All that it transfers has to have the ordinary priority. */
    if ((pci_read(function, PCI_ID) & 0xFFFF) == VENDOR_INTEL)
        pci_write(function, INTEL_TRAFFIC_CLASS,
                  pci_read(function, INTEL_TRAFFIC_CLASS) & ~INTEL_TRAFFIC_CLASS_ALL);
    if (!allocate_frame(controller, &controller->frame))
        return "there is no memory that it can use";
    controller->memory = phys_to_virt(controller->frame);
    memset(controller->memory, 0, PAGE_SIZE);
    cache_flush(controller->memory, PAGE_SIZE);
    pci_enable(function, PCI_COMMAND_MEMORY | PCI_COMMAND_BUS_MASTER);
    start_rings(controller);

    for (unsigned i = 0; i < MAX_CODECS && !controller->codec; i++) {
        if (codecs & 1u << i)
            controller->codec = hda_codec_create(controller, i);
    }
    if (!controller->codec)
        return "it has no analog output";
    controller->silent = 0; /* the others do not matter any more */
    if (!allocate_pieces(controller))
        return "there is no memory that it can use";
    controller->card.operations = &operations;
    return sound_register(&controller->card) ? NULL : "memory is exhausted";
}

/* Put a controller that is not used back into reset. */
static void give_up(struct hda_controller *controller)
{
    volatile struct registers *registers = controller->registers;
    if (registers) {
        registers->control &= ~CONTROL_RUNNING;
        if (!wait_for(&registers->control, CONTROL_RUNNING, 0, RESET_TIMEOUT))
            return; /* it might still use the memory */
    }
    for (unsigned i = 0; i < SOUND_PIECES; i++)
        free_frame(controller->card.pieces[i]);
    free_frame(controller->frame);
    kfree(controller->codec);
    kfree(controller);
}

static void check_function(const struct pci_function *function)
{
    if (found)
        return;
    struct hda_controller *controller = kmalloc(sizeof(*controller));
    if (!controller)
        return;
    memset(controller, 0, sizeof(*controller));
    controller->function = *function;
    kprintf("hda: controller at PCI %02x:%02x.%u\n", function->bus, function->device,
            function->number);
    const char *problem = set_up(controller);
    found = !problem;
    if (problem) {
        kprintf("hda: ignoring it, as %s\n", problem);
        give_up(controller);
    }
}

/* Older ones of this class are of another kind, which has ports. */
static void check_audio_function(const struct pci_function *function)
{
    if ((pci_read(function, PCI_ID) & 0xFFFF) == VENDOR_INTEL &&
        !(pci_read(function, PCI_BASE_ADDRESS) & BASE_ADDRESS_IO))
        check_function(function);
}

void hda_init(void)
{
    pci_find(CLASS_HDA, check_function);
    pci_find(CLASS_AUDIO, check_audio_function);
}
