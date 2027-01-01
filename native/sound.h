// Between sound.c, which plays audio files and keeps what Livebeat hears, and the files of each system beside it.
#pragma once
#include "viz.h"

// The thread that brings the sound, one at a time: puts frames of `channels` samples behind those Livebeat has heard,
// mixed down to mono. Without samples they are silence.
void heard_put(const float *samples, uint32_t channels, uint32_t frames);
void heard_rate(float rate);
// What was heard, in stereo and through the filters for the ears, for someone else than this computer. As far as the
// visuals are, so both go out together. `*at` is where that one reader is: 0 begins with what comes next.
uint32_t heard_since(uint64_t *at, float (*stereo)[2], uint32_t most);
// Sound that comes in live under a name, channel by channel, for the voices of that name. Any one thread.
void live_put(const char *name, const float *samples, size_t stride, uint32_t channels, uint32_t frames, uint32_t rate);

// An audio file, read by one thread: song.m on macOS, song.c on Windows and Linux.
typedef struct Song Song;
enum { MOST_CHANNELS = 8 };
typedef struct { double rate, seconds; uint32_t channels; } SongShape;
Song *song_open(const uint8_t *path, size_t len, SongShape *shape); // NULL and a reason when it cannot be played
size_t song_read(Song *song, float *samples, size_t frames); // less than asked for only at its end
bool song_seek(Song *song, double second);
void song_close(Song *song);

// What the computer plays through, in stereo at any rate: the output called `name`, or whichever the system uses now when
// that is empty. Its thread calls `speaker_fill`, which never waits. The rest belongs to the window's thread.
bool speaker_open(double rate, const char *name); // false and a reason when there is none
void speaker_close(void); // no call comes after this
double speaker_delay(void); // the seconds until what is filled in now can be heard, less than 0 while nobody knows
bool speaker_lost(void); // whether the output it opened is gone, so it has to be opened anew
// Whether the input would hear what is played there, and the reason. It would go round and round, and get loud.
bool speaker_loops(const char *name);
void speaker_fill(float *stereo, uint32_t frames);
