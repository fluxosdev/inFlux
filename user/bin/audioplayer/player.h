#pragma once

#include <influx.h>

#define PLAYER_PROGRAM "audioplayer"
#define PLAYER_WORKER "--play-file"

enum playback_event {
    PLAYBACK_STARTED,
    PLAYBACK_PAUSED,
    PLAYBACK_FINISHED,
    PLAYBACK_ERROR,
};

/* The worker receives a byte on stdin to toggle pause and sends these events on stdout. */
struct playback_reply {
    enum playback_event event;
    uint64_t position, duration; /* milliseconds */
    char problem[96];
};

int play_track(const char *path);
