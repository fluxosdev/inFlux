#include <sound.h>
#include <wave.h>

#include "player.h"

/* Decoding and writes to the sound card can wait, so they run in a child process. */

struct playback {
    int sound;
    unsigned rate;
    uint64_t frames, duration;
};

static int report_state(enum playback_event event, const struct playback *playback)
{
    struct playback_reply reply = {
        .event = event,
        .position = playback->frames * 1000 / playback->rate,
        .duration = playback->duration,
    };
    return write_all(STDOUT, &reply, sizeof(reply));
}

static int report_error(const char *problem)
{
    struct playback_reply reply = { .event = PLAYBACK_ERROR };
    snprintf(reply.problem, sizeof(reply.problem), "%s", problem);
    write_all(STDOUT, &reply, sizeof(reply));
    return 1;
}

static const char *card_problem(int error)
{
    switch (error) {
    case -ENODEV: return "There is no sound card.";
    case -EBUSY:  return "Another program is using the sound card.";
    case -EIO:    return "The sound card could not play this file.";
    default:      return error_text(error);
    }
}

static int read_command(void)
{
    char command;
    int64_t result = read(STDIN, &command, sizeof(command));
    return result > 0 ? 0 : result < 0 ? (int)result : -EPIPE;
}

static int pause_playback(struct playback *playback)
{
    /* Let the queued samples finish before pausing, so resuming keeps every sample. */
    close(playback->sound);
    playback->sound = -1;
    int error = report_state(PLAYBACK_PAUSED, playback);
    if (!error)
        error = read_command();
    if (error)
        return error;
    playback->sound = sound_open(playback->rate);
    return playback->sound < 0 ? playback->sound : report_state(PLAYBACK_STARTED, playback);
}

static int submit_samples(const int16_t *samples, size_t count, void *context)
{
    struct playback *playback = context;
    uint64_t ready;
    int error = wait_files((const int[]){ STDIN }, 1, &ready, 0);
    if (error > 0) {
        error = read_command();
        if (!error)
            error = pause_playback(playback);
    }
    if (error)
        return error;
    error = write_all(playback->sound, samples, count * sizeof(*samples));
    if (!error)
        playback->frames += count / 2;
    return error;
}

int play_track(const char *path)
{
    static struct wave_input input;
    struct file_status status;
    int error = stat(path, &status);
    if (error)
        return report_error(error_text(error));
    if (status.type != INODE_FILE)
        return report_error("Choose a WAV file.");
    input.fd = open(path, O_RDONLY);
    if (input.fd < 0)
        return report_error(error_text(input.fd));

    struct wave wave;
    const char *problem = wave_read_header(&input, &wave);
    if (input.error)
        return report_error(error_text(input.error));
    if (problem)
        return report_error(problem);
    if (wave.left < wave.frame_size)
        return report_error("The file contains no audio samples.");

    struct playback playback = {
        .rate = wave.rate,
        .duration = (uint64_t)(wave.left / wave.frame_size) * 1000 / wave.rate,
    };
    playback.sound = wave_open_output(&playback.rate);
    if (playback.sound < 0)
        return report_error(card_problem(playback.sound));

    error = report_state(PLAYBACK_STARTED, &playback);
    if (!error)
        error = wave_play_samples(&input, &wave, playback.rate, submit_samples, &playback);
    if (playback.sound >= 0)
        close(playback.sound);
    close(input.fd);
    if (error && error != -EPIPE)
        return report_error(card_problem(error));
    if (error)
        return 1;
    if (input.error)
        return report_error(error_text(input.error));
    if (wave.left >= wave.frame_size)
        return report_error("The WAV file ended before all samples could be read.");
    return report_state(PLAYBACK_FINISHED, &playback) ? 1 : 0;
}
