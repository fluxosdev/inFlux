#include <stddef.h>

#include "abi/errno.h"
#include "abi/sound.h"
#include "arch/x86_64/timer.h"
#include "drivers/hda/hda.h"
#include "lib/kprintf.h"
#include "lib/string.h"
#include "mm/heap.h"
#include "proc/thread.h"

/*
 * A codec consists of numbered nodes. The first one, the root, contains function groups, of which
 * the one for audio contains widgets: converters, which turn numbers into a signal, mixers and
 * selectors, which have several inputs, and pins, which are jacks or lead to a speaker. Each widget
 * has a list of others that its input can come from, so we start at a pin and look for the
 * shortest way back to a converter. How they are connected is different for every kind of codec.
 *
 * All outputs play the same, so it does not matter what is plugged in where.
 */

/* --- Commands -------------------------------------------------------------- */

/* The lower bits, 8 or 16 of them, are for a value. */
#define GET_PARAMETER     0xF0000u
#define GET_CONNECTIONS   0xF0200u
#define GET_POWER         0xF0500u
#define GET_SENSE         0xF0900u
#define GET_CONFIGURATION 0xF1C00u
#define SET_CONNECTION    0x70100u
#define SET_POWER         0x70500u
#define SET_STREAM        0x70600u /* and, in the lower half, the first channel of it */
#define SET_PIN           0x70700u
#define START_SENSE       0x70900u
#define SET_POWER_AMP     0x70C00u
#define SET_FORMAT        0x20000u
#define SET_AMPLIFIER     0x30000u

#define PARAMETER_VENDOR           0x00
#define PARAMETER_NODES            0x04 /* the first one in the upper half, and how many */
#define PARAMETER_GROUP_TYPE       0x05
#define PARAMETER_WIDGET           0x09
#define PARAMETER_FORMATS          0x0A
#define PARAMETER_PIN              0x0C
#define PARAMETER_INPUT_AMPLIFIER  0x0D
#define PARAMETER_CONNECTIONS      0x0E
#define PARAMETER_OUTPUT_AMPLIFIER 0x12

#define ROOT        0
#define GROUP_AUDIO 1

#define VENDOR_REALTEK 0x10EC

static const struct {
    unsigned vendor;
    const char *name;
} vendors[] = {
    { 0x1013, "Cirrus Logic" }, { 0x1102, "Creative" }, { 0x1106, "VIA" },
    { VENDOR_REALTEK, "Realtek" }, { 0x111D, "IDT" }, { 0x11D4, "Analog Devices" },
    { 0x13F6, "C-Media" }, { 0x14F1, "Conexant" }, { 0x1AF4, "QEMU" }, { 0x8384, "SigmaTel" },
};

/* PARAMETER_WIDGET */
#define WIDGET_INPUT_AMPLIFIER  0x002u
#define WIDGET_OUTPUT_AMPLIFIER 0x004u
#define WIDGET_OWN_AMPLIFIERS   0x008u /* else they are like the group says */
#define WIDGET_OWN_FORMATS      0x010u
#define WIDGET_CONNECTIONS      0x100u
#define WIDGET_DIGITAL          0x200u
#define WIDGET_POWER            0x400u
#define WIDGET_TYPE_SHIFT       20

enum widget_type {
    WIDGET_CONVERTER = 0,
    WIDGET_MIXER = 2,
    WIDGET_SELECTOR = 3,
    WIDGET_PIN = 4,
};

/* PARAMETER_CONNECTIONS, and what is in the list. */
#define CONNECTIONS_COUNT 0x7Fu
#define CONNECTIONS_LONG  0x80u /* entries have 16 bits instead of 8 */

/* PARAMETER_PIN */
#define PIN_NEEDS_START 0x00002u /* it has to be told to look what is plugged in */
#define PIN_HAS_SENSE   0x00004u
#define PIN_HEADPHONES  0x00008u /* it is strong enough for them */
#define PIN_OUTPUT      0x00010u
#define PIN_POWER_AMP   0x10000u /* it can switch on another amplifier outside of the codec */

/* SET_PIN */
#define PIN_ENABLE_OUTPUT     0x40u
#define PIN_ENABLE_HEADPHONES 0x80u

#define POWER_AMP_ON 0x02u
#define SENSE_PRESENT 0x80000000u

/* GET_CONFIGURATION: what the maker of the computer has connected to a pin. */
#define CONFIGURATION_CONNECTIVITY 0xC0000000u
#define CONFIGURATION_NOTHING      0x40000000u /* its value for a pin that leads nowhere */
#define CONFIGURATION_FIXED        0x80000000u /* and for something that is built in */
#define CONFIGURATION_DEVICE_SHIFT 20
#define CONFIGURATION_NO_SENSE     0x100u

/* The kinds of devices, in the order that the configuration has them. */
static const struct {
    enum sound_output_kind kind;
    const char *name;
} devices[] = {
    { SOUND_LINE_OUT, "line out" },
    { SOUND_SPEAKER, "speaker" },
    { SOUND_HEADPHONES, "headphones" },
};

#define DEVICE_KINDS (sizeof(devices) / sizeof(devices[0]))

/* From the parameters of an amplifier, the setting with which it changes nothing. */
#define AMPLIFIER_UNITY(parameter) ((parameter) & 0x7F)

/* SET_AMPLIFIER */
#define AMPLIFIER_OUTPUT      0x8000u
#define AMPLIFIER_INPUT       0x4000u
#define AMPLIFIER_BOTH_SIDES  0x3000u
#define AMPLIFIER_INDEX_SHIFT 8
#define AMPLIFIER_INPUTS      16
#define AMPLIFIER_MUTE        0x0080u

/* PARAMETER_FORMATS: the rates are in the lower bits, in the order below. */
#define FORMATS_16_BITS (1u << 17)

/* For SET_FORMAT. The rate is one of two, multiplied and divided. */
#define FORMAT_44100         (1u << 14) /* instead of 48000 */
#define FORMAT_MULTIPLIED(n) ((n - 1u) << 11)
#define FORMAT_DIVIDED(n)    ((n - 1u) << 8)
#define FORMAT_16_BITS       (1u << 4)
#define FORMAT_TWO_CHANNELS  1u

static const struct {
    unsigned rate, format;
} rates[] = {
    { 8000, FORMAT_DIVIDED(6) },
    { 11025, FORMAT_44100 | FORMAT_DIVIDED(4) },
    { 16000, FORMAT_DIVIDED(3) },
    { 22050, FORMAT_44100 | FORMAT_DIVIDED(2) },
    { 32000, FORMAT_MULTIPLIED(2) | FORMAT_DIVIDED(3) },
    { 44100, FORMAT_44100 },
    { 48000, 0 },
    { 88200, FORMAT_44100 | FORMAT_MULTIPLIED(2) },
    { 96000, FORMAT_MULTIPLIED(2) },
    { 176400, FORMAT_44100 | FORMAT_MULTIPLIED(4) },
    { 192000, FORMAT_MULTIPLIED(4) },
};

/* --------------------------------------------------------------------------- */

#define MAX_WIDGETS     128
#define MAX_CONNECTIONS 32
#define MAX_OUTPUTS     SOUND_MAX_OUTPUTS
#define MAX_STEPS       5 /* widgets between a pin and a converter */

#define POWER_TIMEOUT 500 /* milliseconds */

struct widget {
    bool exists;
    enum widget_type type;
    uint32_t parameters;
    uint32_t input_amplifier, output_amplifier; /* their parameters, if there are such */
    uint8_t connections[MAX_CONNECTIONS];
    unsigned connection_count;
    bool is_connected; /* the way from a converter to here is set up */
};

struct output {
    uint8_t pin;
    enum sound_output_kind kind;
    uint8_t setting; /* for SET_PIN */
    bool has_sense;
    bool needs_start;
};

struct hda_codec {
    struct hda_controller *controller;
    unsigned number;
    uint8_t group; /* the node of the function group for audio */
    unsigned vendor;
    struct widget widgets[MAX_WIDGETS];
    struct output outputs[MAX_OUTPUTS];
    unsigned output_count;
    uint8_t converters[MAX_OUTPUTS]; /* the ones that are used */
    unsigned converter_count;
    uint32_t formats; /* that all of these have */
    bool are_speakers_off;
};

static uint32_t command(const struct hda_codec *codec, uint8_t node, uint32_t what)
{
    return hda_command(codec->controller, codec->number, (uint32_t)node << 20 | what);
}

static uint32_t get_parameter(const struct hda_codec *codec, uint8_t node, uint32_t parameter)
{
    return command(codec, node, GET_PARAMETER | parameter);
}

/* --- Widgets --------------------------------------------------------------- */

static void read_connections(const struct hda_codec *codec, uint8_t node, struct widget *widget)
{
    uint32_t length = get_parameter(codec, node, PARAMETER_CONNECTIONS);
    unsigned bits = length & CONNECTIONS_LONG ? 16 : 8, per_answer = 32 / bits;
    uint32_t entries = 0, range = 1u << (bits - 1);
    unsigned previous = 0;
    for (unsigned i = 0; i < (length & CONNECTIONS_COUNT); i++) {
        if (i % per_answer == 0)
            entries = command(codec, node, GET_CONNECTIONS | i);
        uint32_t entry = entries >> i % per_answer * bits & (2 * range - 1);
        unsigned last = entry & (range - 1);
        /* An entry can also stand for all nodes from the previous one to this. */
        unsigned first = entry & range && i > 0 ? previous + 1 : last;
        for (unsigned next = first; next <= last; next++) {
            if (widget->connection_count < MAX_CONNECTIONS)
                widget->connections[widget->connection_count++] = next < MAX_WIDGETS ? next : ROOT;
        }
        previous = last;
    }
}

static void read_widget(struct hda_codec *codec, uint8_t node)
{
    struct widget *widget = &codec->widgets[node];
    uint32_t parameters = get_parameter(codec, node, PARAMETER_WIDGET);
    widget->exists = true;
    widget->parameters = parameters;
    widget->type = parameters >> WIDGET_TYPE_SHIFT & 0xF;
    uint8_t source = parameters & WIDGET_OWN_AMPLIFIERS ? node : codec->group;
    if (parameters & WIDGET_INPUT_AMPLIFIER)
        widget->input_amplifier = get_parameter(codec, source, PARAMETER_INPUT_AMPLIFIER);
    if (parameters & WIDGET_OUTPUT_AMPLIFIER)
        widget->output_amplifier = get_parameter(codec, source, PARAMETER_OUTPUT_AMPLIFIER);
    if (parameters & WIDGET_CONNECTIONS)
        read_connections(codec, node, widget);
}

/* Find the function group for audio, switch it on, and read all about its widgets. Returns false if
 * there is no such group. */
static bool read_codec(struct hda_codec *codec)
{
    codec->vendor = get_parameter(codec, ROOT, PARAMETER_VENDOR);
    uint32_t groups = get_parameter(codec, ROOT, PARAMETER_NODES);
    unsigned group = groups >> 16 & 0xFF, end = group + (groups & 0xFF);
    while (group < end && group < MAX_WIDGETS &&
           (get_parameter(codec, (uint8_t)group, PARAMETER_GROUP_TYPE) & 0xFF) != GROUP_AUDIO)
        group++;
    if (group >= end || group >= MAX_WIDGETS)
        return false;
    codec->group = (uint8_t)group;

    command(codec, codec->group, SET_POWER);
    uint32_t nodes = get_parameter(codec, codec->group, PARAMETER_NODES);
    unsigned first = nodes >> 16 & 0xFF;
    for (unsigned node = first; node < first + (nodes & 0xFF) && node < MAX_WIDGETS; node++) {
        read_widget(codec, (uint8_t)node);
        if (codec->widgets[node].parameters & WIDGET_POWER)
            command(codec, (uint8_t)node, SET_POWER);
    }
    /* Bits 4 to 7 are the state it is in, and 0 is fully on. */
    uint64_t deadline = timer_ticks_after(POWER_TIMEOUT);
    while (command(codec, codec->group, GET_POWER) & 0xF0 && timer_ticks() < deadline)
        thread_pause(1);
    return true;
}

/* --- Ways ------------------------------------------------------------------ */

/* Pass on one input of a widget, which has no meaning for a converter, at the level that it has. */
static void open_widget(struct hda_codec *codec, uint8_t node, unsigned input)
{
    struct widget *widget = &codec->widgets[node];
    widget->is_connected = true;

    /* The amplifiers for inputs of a pin are for microphones. */
    if (widget->parameters & WIDGET_INPUT_AMPLIFIER && widget->type != WIDGET_PIN) {
        for (unsigned i = 0; i < widget->connection_count && i < AMPLIFIER_INPUTS; i++)
            command(codec, node, SET_AMPLIFIER | AMPLIFIER_INPUT | AMPLIFIER_BOTH_SIDES |
                    i << AMPLIFIER_INDEX_SHIFT |
                    (i == input ? AMPLIFIER_UNITY(widget->input_amplifier) : AMPLIFIER_MUTE));
    }
    if (widget->type != WIDGET_MIXER && widget->connection_count > 1)
        command(codec, node, SET_CONNECTION | input);

    if (widget->parameters & WIDGET_OUTPUT_AMPLIFIER)
        command(codec, node, SET_AMPLIFIER | AMPLIFIER_OUTPUT | AMPLIFIER_BOTH_SIDES |
                AMPLIFIER_UNITY(widget->output_amplifier));
}

/* Set up a way from a converter to a mixer or selector, with at most so many others in between.
 * Returns false if there is none. Parts of the way can already be in use for another pin. */
static bool connect(struct hda_codec *codec, uint8_t node, unsigned steps)
{
    const struct widget *widget = &codec->widgets[node];
    if (!widget->exists || widget->parameters & WIDGET_DIGITAL || widget->type == WIDGET_PIN)
        return false;
    if (widget->is_connected)
        return true;
    if (widget->type == WIDGET_CONVERTER) {
        codec->converters[codec->converter_count++] = node;
        open_widget(codec, node, 0);
        return true;
    }
    if (steps == 0 || (widget->type != WIDGET_MIXER && widget->type != WIDGET_SELECTOR))
        return false;
    for (unsigned i = 0; i < widget->connection_count; i++) {
        if (connect(codec, widget->connections[i], steps - 1)) {
            open_widget(codec, node, i);
            return true;
        }
    }
    return false;
}

static bool connect_pin(struct hda_codec *codec, uint8_t pin)
{
    const struct widget *widget = &codec->widgets[pin];
    for (unsigned steps = 0; steps <= MAX_STEPS; steps++) {
        for (unsigned i = 0; i < widget->connection_count; i++) {
            if (connect(codec, widget->connections[i], steps)) {
                open_widget(codec, pin, i);
                return true;
            }
        }
    }
    return false;
}

/* Use a pin if something for playing sound is connected to it. */
static void add_output(struct hda_codec *codec, uint8_t pin)
{
    if (codec->widgets[pin].type != WIDGET_PIN || codec->widgets[pin].parameters & WIDGET_DIGITAL)
        return;
    uint32_t abilities = get_parameter(codec, pin, PARAMETER_PIN);
    uint32_t configuration = command(codec, pin, GET_CONFIGURATION);
    uint32_t connectivity = configuration & CONFIGURATION_CONNECTIVITY;
    unsigned device = configuration >> CONFIGURATION_DEVICE_SHIFT & 0xF;
    if (!(abilities & PIN_OUTPUT) || connectivity == CONFIGURATION_NOTHING ||
        device >= DEVICE_KINDS || codec->output_count == MAX_OUTPUTS || !connect_pin(codec, pin))
        return;

    struct output *output = &codec->outputs[codec->output_count++];
    *output = (struct output){
        .pin = pin,
        .kind = devices[device].kind,
        .setting = PIN_ENABLE_OUTPUT,
        .has_sense = abilities & PIN_HAS_SENSE && connectivity != CONFIGURATION_FIXED &&
                     !(configuration & CONFIGURATION_NO_SENSE),
        /* Those of Realtek always look by themselves, although they say something else. */
        .needs_start = abilities & PIN_NEEDS_START && codec->vendor >> 16 != VENDOR_REALTEK,
    };
    if (output->kind == SOUND_HEADPHONES && abilities & PIN_HEADPHONES)
        output->setting |= PIN_ENABLE_HEADPHONES;
    command(codec, pin, SET_PIN | output->setting);
    if (abilities & PIN_POWER_AMP)
        command(codec, pin, SET_POWER_AMP | POWER_AMP_ON);
    kprintf("hda: %s at pin %02x\n", devices[device].name, pin);
}

/* --------------------------------------------------------------------------- */

static uint32_t get_formats(const struct hda_codec *codec, uint8_t converter)
{
    uint32_t formats = 0;
    if (codec->widgets[converter].parameters & WIDGET_OWN_FORMATS)
        formats = get_parameter(codec, converter, PARAMETER_FORMATS);
    return formats ? formats : get_parameter(codec, codec->group, PARAMETER_FORMATS);
}

struct hda_codec *hda_codec_create(struct hda_controller *controller, unsigned number)
{
    struct hda_codec *codec = kmalloc(sizeof(*codec));
    if (!codec)
        return NULL;
    memset(codec, 0, sizeof(*codec));
    codec->controller = controller;
    codec->number = number;
    if (read_codec(codec)) {
        kprintf("hda: codec %04x:%04x\n", codec->vendor >> 16, codec->vendor & 0xFFFF);
        for (unsigned pin = 0; pin < MAX_WIDGETS; pin++)
            add_output(codec, (uint8_t)pin);
    }
    if (codec->output_count == 0 || !hda_answers(controller, number)) {
        kfree(codec);
        return NULL;
    }
    codec->formats = UINT32_MAX;
    for (unsigned i = 0; i < codec->converter_count; i++)
        codec->formats &= get_formats(codec, codec->converters[i]);
    return codec;
}

int hda_codec_format(const struct hda_codec *codec, unsigned rate)
{
    if (!(codec->formats & FORMATS_16_BITS))
        return -EINVAL;
    for (unsigned i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
        if (rates[i].rate == rate && codec->formats & 1u << i)
            return (int)(rates[i].format | FORMAT_16_BITS | FORMAT_TWO_CHANNELS);
    }
    return -EINVAL;
}

void hda_codec_connect(struct hda_codec *codec, int format, unsigned stream)
{
    for (unsigned i = 0; i < codec->converter_count; i++) {
        command(codec, codec->converters[i], SET_FORMAT | (uint32_t)format);
        command(codec, codec->converters[i], SET_STREAM | stream << 4);
    }
}

void hda_codec_disconnect(struct hda_codec *codec)
{
    for (unsigned i = 0; i < codec->converter_count; i++)
        command(codec, codec->converters[i], SET_STREAM);
}

/* Whether something is plugged in, for a pin that can tell. */
static bool is_used(const struct hda_codec *codec, const struct output *output)
{
    if (output->needs_start)
        command(codec, output->pin, START_SENSE);
    return command(codec, output->pin, GET_SENSE) & SENSE_PRESENT;
}

void hda_codec_look(struct hda_codec *codec)
{
    bool has_speakers = false, is_plugged = false;
    for (unsigned i = 0; i < codec->output_count; i++)
        has_speakers |= codec->outputs[i].kind == SOUND_SPEAKER;
    for (unsigned i = 0; has_speakers && i < codec->output_count; i++) {
        const struct output *output = &codec->outputs[i];
        if (output->kind == SOUND_HEADPHONES && output->has_sense)
            is_plugged |= is_used(codec, output);
    }
    if (is_plugged == codec->are_speakers_off)
        return;
    codec->are_speakers_off = is_plugged;
    for (unsigned i = 0; i < codec->output_count; i++) {
        const struct output *output = &codec->outputs[i];
        if (output->kind == SOUND_SPEAKER)
            command(codec, output->pin, SET_PIN | (is_plugged ? 0 : output->setting));
    }
}

void hda_codec_describe(struct hda_codec *codec, struct sound_info *info)
{
    hda_codec_look(codec);
    info->chip = codec->vendor;
    for (size_t i = 0; i < sizeof(vendors) / sizeof(vendors[0]); i++) {
        if (vendors[i].vendor == codec->vendor >> 16)
            strcpy(info->maker, vendors[i].name);
    }
    info->output_count = (int)codec->output_count;
    for (unsigned i = 0; i < codec->output_count; i++) {
        const struct output *output = &codec->outputs[i];
        info->outputs[i].kind = output->kind;
        if (output->kind == SOUND_SPEAKER)
            info->outputs[i].state = codec->are_speakers_off ? SOUND_OUTPUT_OFF
                                                             : SOUND_OUTPUT_READY;
        else if (output->has_sense)
            info->outputs[i].state = is_used(codec, output) ? SOUND_OUTPUT_READY
                                                            : SOUND_OUTPUT_EMPTY;
    }
}
