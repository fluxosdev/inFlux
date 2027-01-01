#include <sound.h>

/* play: play sound files in the format WAV with samples that are not compressed, one after the
 * other. If the sound card does not have the rate of a file, that is converted. */

#define FORMAT_PCM      1
#define FORMAT_EXTENDED 0xFFFE /* the actual one comes later */
#define FORMAT_SIZE     16     /* bytes that every description of a format has */
#define EXTENDED_SIZE   26     /* up to the actual format */
#define MAX_FRAME_SIZE  64     /* bytes for the samples of all channels at one time */

/* A file that is read from the start to the end, so it can also be a pipe. */
struct input {
    int fd;
    int error;
    size_t position, length;
    uint8_t buffer[32 * 1024];
};

struct wave {
    unsigned rate;
    unsigned sample_size, frame_size; /* bytes */
    uint32_t left;                    /* bytes of samples that have not been read yet */
};

/* Get some bytes, or skip them if `data` is NULL. Returns false if there are not as many. */
static bool get(struct input *input, void *data, size_t size)
{
    uint8_t *bytes = data;
    while (size > 0) {
        if (input->position == input->length) {
            int64_t count = read(input->fd, input->buffer, sizeof(input->buffer));
            if (count <= 0) {
                input->error = (int)count;
                return false;
            }
            input->position = 0;
            input->length = (size_t)count;
        }
        size_t chunk = input->length - input->position;
        if (chunk > size)
            chunk = size;
        if (bytes) {
            memcpy(bytes, input->buffer + input->position, chunk);
            bytes += chunk;
        }
        input->position += chunk;
        size -= chunk;
    }
    return true;
}

static unsigned number(const uint8_t *bytes, int size)
{
    unsigned value = 0;
    while (size-- > 0)
        value = value << 8 | bytes[size];
    return value;
}

/* Read everything before the samples. Returns NULL, or what is wrong with it. */
static const char *read_header(struct input *input, struct wave *wave)
{
    uint8_t header[12], chunk[8], format[EXTENDED_SIZE] = { 0 };
    bool has_format = false;
    if (!get(input, header, sizeof(header)) || memcmp(header, "RIFF", 4) != 0 ||
        memcmp(header + 8, "WAVE", 4) != 0)
        return "not a WAV file";
    for (;;) {
        if (!get(input, chunk, sizeof(chunk)))
            return "there is no sound in it";
        uint32_t size = number(chunk + 4, 4);
        if (memcmp(chunk, "data", 4) == 0) {
            wave->left = size;
            break;
        }
        size_t used = 0;
        if (memcmp(chunk, "fmt ", 4) == 0 && size >= FORMAT_SIZE) {
            used = size < sizeof(format) ? size : sizeof(format);
            has_format = get(input, format, used);
        }
        /* The next one starts at an even position. */
        if (!get(input, NULL, (size_t)size - used + size % 2))
            return "there is no sound in it";
    }
    unsigned kind = number(format, 2), channels = number(format + 2, 2);
    if (kind == FORMAT_EXTENDED)
        kind = number(format + 24, 2);
    wave->rate = number(format + 4, 4);
    wave->frame_size = number(format + 12, 2);
    if (!has_format || kind != FORMAT_PCM || channels == 0 || wave->rate == 0 ||
        wave->frame_size == 0 || wave->frame_size > MAX_FRAME_SIZE ||
        wave->frame_size % channels != 0 || wave->frame_size / channels > 4)
        return "this kind of WAV file is not supported";
    wave->sample_size = wave->frame_size / channels;
    return NULL;
}

/* Convert a sample to 16 bits. Only those with 8 bits have no sign. */
static int convert(const uint8_t *sample, unsigned size)
{
    return size == 1 ? (sample[0] - 128) * 256 : (int16_t)number(sample + size - 2, 2);
}

/* Get the next samples for the left and right side. Returns false if there are no more. */
static bool read_frame(struct input *input, struct wave *wave, int frame[2])
{
    uint8_t bytes[MAX_FRAME_SIZE];
    if (wave->left < wave->frame_size || !get(input, bytes, wave->frame_size))
        return false;
    wave->left -= wave->frame_size;
    bool is_mono = wave->frame_size == wave->sample_size;
    frame[0] = convert(bytes, wave->sample_size);
    frame[1] = is_mono ? frame[0] : convert(bytes + wave->sample_size, wave->sample_size);
    return true;
}

/* Play the samples at a rate, which can be the one that they have. What is between two of them is
 * on a straight line. Returns 0 or an error. */
static int play_samples(struct input *input, struct wave *wave, int sound, unsigned rate)
{
    static int16_t samples[16 * 1024];
    size_t count = 0;
    int previous[2], next[2];
    if (!read_frame(input, wave, next))
        return 0;
    memcpy(previous, next, sizeof(previous));
    uint64_t position = rate; /* between those two, where `rate` is at the second one */
    for (bool is_last = false;;) {
        while (position >= rate && !is_last) {
            position -= rate;
            memcpy(previous, next, sizeof(previous));
            is_last = !read_frame(input, wave, next);
        }
        if (position >= rate || count == sizeof(samples) / sizeof(samples[0])) {
            int error = write_all(sound, samples, count * sizeof(samples[0]));
            if (error || position >= rate)
                return error;
            count = 0;
        }
        for (int side = 0; side < 2; side++)
            samples[count++] = (int16_t)(previous[side] + (int64_t)(next[side] - previous[side]) *
                                                              (int64_t)position / (int64_t)rate);
        position += wave->rate;
    }
}

static void complain_about_card(int error)
{
    if (error == -ENODEV)
        fdprintf(STDERR, "play: there is no sound card\n");
    else if (error == -EIO)
        fdprintf(STDERR, "play: the sound card does not work\n");
    else
        complain("play", "sound card", error);
}

static bool play_file(int fd, const char *name)
{
    static struct input input;
    struct wave wave;
    input = (struct input){ .fd = fd };
    const char *problem = read_header(&input, &wave);
    if (input.error) {
        complain("play", name, input.error);
        return false;
    }
    if (problem) {
        fdprintf(STDERR, "play: %s: %s\n", name, problem);
        return false;
    }

    unsigned rate = wave.rate;
    int sound = sound_open(rate);
    if (sound == -EINVAL) {
        rate = SOUND_RATE;
        sound = sound_open(rate);
    }
    if (sound < 0) {
        complain_about_card(sound);
        return false;
    }
    int error = play_samples(&input, &wave, sound, rate);
    close(sound); /* this waits until all has been played */
    if (error)
        complain_about_card(error);
    if (input.error)
        complain("play", name, input.error);
    return !error && !input.error;
}

int main(int argc, char **argv)
{
    (void)argc;
    return process_files("play", argv + 1, play_file) ? 0 : 1;
}
