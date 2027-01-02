#include <wave.h>

/* play: play sound files in the format WAV with samples that are not compressed, one after the
 * other. If the sound card does not have the rate of a file, that is converted. */

static void complain_about_card(int error)
{
    if (error == -ENODEV)
        fdprintf(STDERR, "play: there is no sound card\n");
    else if (error == -EIO)
        fdprintf(STDERR, "play: the sound card does not work\n");
    else
        complain("play", "sound card", error);
}

static int submit_samples(const int16_t *samples, size_t count, void *context)
{
    return write_all(*(const int *)context, samples, count * sizeof(*samples));
}

static bool play_file(int fd, const char *name)
{
    static struct wave_input input;
    struct wave wave;
    input = (struct wave_input){ .fd = fd };
    const char *problem = wave_read_header(&input, &wave);
    if (input.error) {
        complain("play", name, input.error);
        return false;
    }
    if (problem) {
        fdprintf(STDERR, "play: %s: %s\n", name, problem);
        return false;
    }

    unsigned rate = wave.rate;
    int sound = wave_open_output(&rate);
    if (sound < 0) {
        complain_about_card(sound);
        return false;
    }
    int error = wave_play_samples(&input, &wave, rate, submit_samples, &sound);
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
