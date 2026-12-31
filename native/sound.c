// What Livebeat hears, the same on every system: a ring that either an audio device fills (audio.m and audio.c of each) or
// an audio file, which this plays as well.
//
// A file is decoded a second ahead by a thread of its own. The speakers' thread takes from there, so neither the show nor
// the window ever waits for a disk. What Livebeat hears of it lags behind by as much as the speakers do, so that the visuals
// come with the sound.
#include "sound.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#endif

// --- What it hears ------------------------------------------------------------------------

enum { RING = 1 << 18 }; // over 5 seconds, twice the most that wireless speakers lag behind

static float ring[RING];
static atomic_ullong written; // by the thread that brings the sound
static uint64_t consumed;     // by the one reader
static _Atomic float sample_rate = 48000.0f; // until an input starts, which can wait for permission or never happen
typedef struct Track Track;
static _Atomic(Track *) current; // the file that plays, if one does. The window's thread changes it
static atomic_uint behind; // samples a file in the ring is ahead of what comes out of the speakers

void heard_put(const float *samples, uint32_t channels, uint32_t frames) {
    const uint64_t at = atomic_load_explicit(&written, memory_order_relaxed);
    for (uint32_t f = 0; f < frames; f++) {
        float sum = 0.0f;
        if (samples) for (uint32_t c = 0; c < channels; c++) sum += samples[f * channels + c];
        ring[(at + f) % RING] = channels ? sum / (float)channels : 0.0f;
    }
    atomic_store_explicit(&written, at + frames, memory_order_release);
}

void heard_rate(float rate) { atomic_store(&sample_rate, rate); }

float viz_audio_rate(void) { return atomic_load(&sample_rate); }

uint64_t viz_audio_read(float *out, size_t cap) {
    uint64_t end = atomic_load_explicit(&written, memory_order_acquire);
    const uint64_t late = atomic_load(&current) ? atomic_load(&behind) : 0;
    end = end > late ? end - late : 0;
    if (end <= consumed) return 0;
    // After a stall keep only the newest second or so, well clear of the samples being overwritten.
    if (end - consumed > RING / 4) consumed = end - RING / 4;
    uint64_t count = end - consumed;
    if (count > cap) count = cap;
    for (uint64_t i = 0; i < count; i++) out[i] = ring[(consumed + i) % RING];
    consumed += count;
    return count;
}

// --- Playing a file -----------------------------------------------------------------------

enum { AHEAD = 1 << 16, PIECE = 1024, MARKS = 64 }; // frames decoded ahead and at once, and jumps on their way
enum { OPENING, READY, BROKEN };

// From frame `at` of those decoded on, the file goes on at `place`. With `now` what is decoded before that is left out.
typedef struct { uint64_t at; double place; bool now; } Mark;

struct Track {
    uint8_t *path;
    size_t len;
    SongShape shape; // once it is READY
    char problem[512]; // once it is BROKEN
    atomic_int state;
    atomic_bool leave, ended; // nobody plays it any more, and all of it was decoded
    _Atomic double wanted; // the second someone wants to go to, or less than 0
    float frames[AHEAD][2];
    atomic_ullong put, taken;
    Mark marks[MARKS];
    atomic_uint marks_put, marks_taken;
    _Atomic double place; // the second that plays
};

static atomic_int filling; // whether the speakers' thread is in it
static bool speaking;
static double speaking_at;
static char reason[512]; // why there is nothing to play through
static atomic_bool plays = true, loops = true;
static _Atomic float loudness = 1.0f;
static float opened, heard_loud; // where the fades of both are, for the speakers' thread

static void nap(int ms) {
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    nanosleep(&(struct timespec){.tv_nsec = ms * 1000000L}, NULL);
#endif
}

static bool mark(Track *t, double place, bool now) {
    const unsigned at = atomic_load(&t->marks_put);
    if (at - atomic_load(&t->marks_taken) >= MARKS) return false;
    t->marks[at % MARKS] = (Mark){atomic_load(&t->put), place, now};
    atomic_store(&t->marks_put, at + 1);
    return true;
}

static void decode(Track *t, Song *song, float *piece) {
    const uint32_t channels = t->shape.channels;
    bool wraps = false; // a jump back to its start still needs its mark
    double lagged = -1.0;
    for (int naps = 0; !atomic_load(&t->leave);) {
        const double wanted = atomic_load(&t->wanted);
        if (wanted >= 0.0) {
            const bool there = song_seek(song, wanted);
            if (there && !mark(t, wanted, true)) { nap(5); continue; }
            double seen = wanted;
            atomic_compare_exchange_strong(&t->wanted, &seen, -1.0); // or someone wants to go elsewhere by now
            if (!there) continue;
            atomic_store(&t->ended, false);
            wraps = false;
        }
        if (wraps && (wraps = !mark(t, 0.0, false))) { nap(5); continue; }
        const uint64_t put = atomic_load(&t->put), room = AHEAD - (put - atomic_load(&t->taken));
        const bool done = atomic_load(&t->ended);
        if (room < PIECE || (done && !atomic_load(&loops))) {
            // The speakers may have changed, wireless ones lag behind by seconds.
            if (naps++ % 100 == 0) {
                const double lag = speaker_delay();
                if (lag >= 0.0 && fabs(lag - lagged) > 0.005) {
                    lagged = lag;
                    atomic_store(&behind, (unsigned)fmin(lag * t->shape.rate, RING / 2));
                }
            }
            nap(10);
            continue;
        }
        const size_t got = done ? 0 : song_read(song, piece, PIECE);
        for (size_t f = 0; f < got; f++) {
            const float *from = piece + f * channels;
            float *to = t->frames[(put + f) % AHEAD];
            if (channels == 2) to[0] = from[0], to[1] = from[1];
            else {
                // One or many, whose order every kind of file has its own: the same on both sides.
                float sum = 0.0f;
                for (uint32_t c = 0; c < channels; c++) sum += from[c];
                to[0] = to[1] = sum / (float)channels;
            }
        }
        atomic_store(&t->put, put + got);
        if (got == PIECE) continue;
        if (atomic_load(&loops) && put + got > 0 && song_seek(song, 0.0)) {
            atomic_store(&t->ended, false);
            wraps = true;
        } else atomic_store(&t->ended, true);
        if (got == 0) nap(5); // a file without any sound would keep this busy
    }
}

static void play(Track *t) {
    Song *song = song_open(t->path, t->len, &t->shape);
    float *piece = song ? malloc(PIECE * sizeof *piece * t->shape.channels) : NULL;
    if (piece) {
        atomic_store(&t->state, READY);
        decode(t, song, piece);
    } else {
        const uint64_t len = viz_last_error((uint8_t *)t->problem, sizeof t->problem - 1);
        t->problem[len < sizeof t->problem ? len : sizeof t->problem - 1] = 0;
        atomic_store(&t->state, BROKEN);
        while (!atomic_load(&t->leave)) nap(50);
    }
    free(piece);
    if (song) song_close(song);
    free(t->path);
    free(t);
}

#ifdef _WIN32
static DWORD WINAPI work(void *t) { play(t); return 0; }
static bool thread_start(Track *t) {
    const HANDLE thread = CreateThread(NULL, 0, work, t, 0, NULL);
    if (thread) CloseHandle(thread);
    return thread != NULL;
}
#else
static void *work(void *t) { play(t); return NULL; }
static bool thread_start(Track *t) {
    pthread_t thread;
    if (pthread_create(&thread, NULL, work, t) != 0) return false;
    pthread_detach(thread);
    return true;
}
#endif

void speaker_fill(float *stereo, uint32_t frames) {
    atomic_fetch_add(&filling, 1);
    Track *t = atomic_load(&current);
    uint32_t n = 0;
    float mono[256];
    uint64_t taken = 0, put = 0;
    unsigned at = 0, last = 0;
    double place = 0.0;
    if (t) {
        taken = atomic_load(&t->taken), at = atomic_load(&t->marks_taken), last = atomic_load(&t->marks_put);
        put = atomic_load(&t->put), place = atomic_load(&t->place);
        // Someone went elsewhere: what is decoded before that is old.
        for (unsigned m = at; m != last; m++) if (t->marks[m % MARKS].now) taken = t->marks[m % MARKS].at, place = t->marks[m % MARKS].place, at = m + 1;
    }
    const bool on = t && atomic_load(&plays), repeats = atomic_load(&loops);
    const float loud = atomic_load(&loudness), step = 1.0f / 256.0f;
    for (uint32_t f = 0; f < frames; f++) {
        float left = 0.0f, right = 0.0f;
        opened += ((on ? 1.0f : 0.0f) - opened) * step; // fades, or a pause would click
        heard_loud += (loud - heard_loud) * step;
        if (t && (on || opened > 0.001f)) {
            // Decoded ahead, the next round may be there already when it is to play once.
            const bool over = at != last && t->marks[at % MARKS].at <= taken && !repeats;
            while (!over && at != last && t->marks[at % MARKS].at <= taken) place = t->marks[at++ % MARKS].place;
            if (taken < put && !over) {
                left = t->frames[taken % AHEAD][0] * opened, right = t->frames[taken % AHEAD][1] * opened;
                taken++;
                place += 1.0 / t->shape.rate;
            }
        }
        stereo[f * 2] = left * heard_loud, stereo[f * 2 + 1] = right * heard_loud;
        // The visuals see all of it, however softly it plays.
        mono[n++] = (left + right) * 0.5f;
        if (n == 256 || f + 1 == frames) heard_put(mono, 1, n), n = 0;
    }
    if (t) {
        atomic_store(&t->place, place);
        atomic_store(&t->marks_taken, at);
        atomic_store(&t->taken, taken);
    }
    atomic_fetch_sub(&filling, 1);
}

// The window's thread from here on.

static void let_go(void) {
    Track *t = atomic_exchange(&current, NULL);
    if (!t) return;
    while (atomic_load(&filling) > 0) nap(1);
    atomic_store(&t->leave, true); // its own thread frees it
}

static void hush(void) {
    if (speaking) speaker_close();
    speaking = false;
}

uint64_t viz_song_play(const uint8_t *path, size_t len) {
    Track *t = atomic_load(&current);
    if (t && t->len == len && memcmp(t->path, path, len) == 0) return 1;
    let_go();
    if (!(t = calloc(1, sizeof *t)) || !(t->path = malloc(len + 1))) {
        free(t);
        viz_fail("out of memory");
        return 0;
    }
    memcpy(t->path, path, len);
    t->len = len;
    atomic_store(&t->wanted, -1.0);
    if (!thread_start(t)) {
        free(t->path);
        free(t);
        viz_fail("could not start playing");
        return 0;
    }
    atomic_store(&current, t);
    return 1;
}

void viz_song_stop(void) {
    let_go();
    hush();
}

void viz_song_set(uint32_t playing, float level, uint32_t repeats) {
    atomic_store(&plays, playing != 0);
    atomic_store(&loudness, level < 0.0f ? 0.0f : level > 1.0f ? 1.0f : level);
    atomic_store(&loops, repeats != 0);
}

void viz_song_seek(float share) {
    Track *t = atomic_load(&current);
    if (!t || atomic_load(&t->state) != READY) return;
    const double to = fmin(fmax(share, 0.0), 1.0) * t->shape.seconds;
    atomic_store(&t->wanted, fmin(to, fmax(t->shape.seconds - 0.05, 0.0)));
}

uint64_t viz_song_about(float *out, size_t count, uint8_t *problem, size_t cap) {
    for (size_t i = 0; i < count; i++) out[i] = 0.0f;
    Track *t = atomic_load(&current);
    if (!t || count < 2) return 0;
    const int state = atomic_load(&t->state);
    if (state == OPENING) return 0;
    const char *why = t->problem;
    if (state == READY) {
        // Only now is its rate known, which may be another one than that of the last file.
        if (speaking && speaking_at != t->shape.rate) hush();
        static time_t tried; // without an output it looks for one every second
        if (!speaking && tried != time(NULL)) {
            tried = time(NULL);
            if ((speaking = speaker_open(speaking_at = t->shape.rate))) heard_rate((float)speaking_at);
            else {
                const uint64_t len = viz_last_error((uint8_t *)reason, sizeof reason - 1);
                reason[len < sizeof reason ? len : sizeof reason - 1] = 0;
            }
        }
        out[0] = (float)fmin(atomic_load(&t->place), t->shape.seconds);
        out[1] = (float)t->shape.seconds;
        if (speaking) return 0;
        why = reason;
    }
    const size_t len = strlen(why);
    memcpy(problem, why, len < cap ? len : cap);
    return len < cap ? len : cap;
}
