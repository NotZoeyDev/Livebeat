// Between sound.c, which plays audio files and keeps what Livebeat hears, and the files of each system beside it.
#pragma once
#include "viz.h"

// The thread that brings the sound, one at a time: puts frames of `channels` samples behind those Livebeat has heard,
// mixed down to mono. Without samples they are silence.
void heard_put(const float *samples, uint32_t channels, uint32_t frames);
void heard_rate(float rate);

// An audio file, read by one thread: song.m on macOS, song.c on Windows and Linux.
typedef struct Song Song;
enum { MOST_CHANNELS = 8 };
typedef struct { double rate, seconds; uint32_t channels; } SongShape;
Song *song_open(const uint8_t *path, size_t len, SongShape *shape); // NULL and a reason when it cannot be played
size_t song_read(Song *song, float *samples, size_t frames); // less than asked for only at its end
bool song_seek(Song *song, double second);
void song_close(Song *song);

// What the computer plays through, in stereo at any rate. Its thread calls `speaker_fill`, which never waits.
bool speaker_open(double rate); // false and a reason when there is none
void speaker_close(void); // no call comes after this
double speaker_delay(void); // the seconds until what is filled in now can be heard
void speaker_fill(float *stereo, uint32_t frames);
