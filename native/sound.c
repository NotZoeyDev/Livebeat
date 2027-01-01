// What Livebeat hears, the same on every system: a ring that either an audio device fills (audio.m and audio.c of each) or
// an audio file, which this plays as well.
//
// A file is decoded a second ahead by a thread of its own. The speakers' thread takes from there, so neither the show nor
// the window ever waits for a disk. What a device brings can go on to the speakers as well. What Livebeat hears of what it
// plays lags behind by as much as the speakers do, so that the visuals come with the sound.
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

// --- Filters ------------------------------------------------------------------------------

enum { FILTERS = 16, PASSES = 5 }; // the numbers of one: g and k of a state variable filter, and how much of what
                                  // goes in, of its band and of its low part comes out
static const float THROUGH[PASSES] = {0.1f, 1.414f, 1.0f, 0.0f, 0.0f};
typedef struct { float now[PASSES], band[2], low[2]; bool used; } Filter;
static Filter for_visuals[FILTERS], for_ears[FILTERS], for_others[FILTERS]; // of the render thread, of the speakers' thread, and of `heard_since`
static float seen[FILTERS][PASSES];
static _Atomic float spoken[FILTERS][PASSES];
static atomic_bool filters_set;

// Every number glides, so neither a knob nor another kind of filter clicks.
static void filter_run(Filter *f, const float *wanted, float *samples, uint32_t channels, size_t frames) {
    bool idle = true;
    for (int i = 2; i < PASSES; i++) idle &= wanted[i] == THROUGH[i] && (!f->used || fabsf(f->now[i] - THROUGH[i]) < 1e-4f);
    if (idle) {
        f->used = false;
        return;
    }
    if (!f->used) {
        *f = (Filter){.used = true};
        memcpy(f->now, THROUGH, sizeof f->now);
        f->now[0] = wanted[0], f->now[1] = wanted[1];
    }
    for (size_t n = 0; n < frames; n++) {
        // The cutoff by its share, or a leap from low to high would be over within a few samples.
        f->now[0] += fminf(fmaxf((wanted[0] - f->now[0]) * (1.0f / 256.0f), f->now[0] * -0.01f), f->now[0] * 0.01f);
        for (int i = 1; i < PASSES; i++) f->now[i] += (wanted[i] - f->now[i]) * (1.0f / 256.0f);
        const float g = f->now[0], a = 1.0f / (1.0f + g * (g + f->now[1]));
        for (uint32_t c = 0; c < channels; c++) {
            float *s = samples + n * channels + c;
            const float rest = *s - f->low[c], band = a * f->band[c] + g * a * rest, low = f->low[c] + g * band;
            f->band[c] = 2.0f * band - f->band[c];
            f->low[c] = 2.0f * low - f->low[c];
            *s = f->now[2] * *s + f->now[3] * band + f->now[4] * low;
        }
    }
    for (uint32_t c = 0; c < channels; c++) {
        if (!(fabsf(f->band[c]) > 1e-15f)) f->band[c] = 0.0f; // numbers this small are slow, and a broken one would stay
        if (!(fabsf(f->low[c]) > 1e-15f)) f->low[c] = 0.0f;
    }
}

// --- What it hears ------------------------------------------------------------------------

enum { RING = 1 << 18 }; // over 5 seconds, twice the most that wireless speakers lag behind

static float ring[RING], sides[RING][2]; // what the visuals see, and the same in stereo
static atomic_ullong written; // by the thread that brings the sound
static uint64_t consumed;     // by the one reader
static float fresh[1 << 14]; // what it read last, before any filter
static size_t fresh_count;
static _Atomic float sample_rate = 48000.0f; // until an input starts, which can wait for permission or never happen
typedef struct Track Track;
static _Atomic(Track *) current; // the file that plays, if one does. The window's thread changes it
static atomic_uint behind; // samples what is in the ring is ahead of what comes out of the speakers

enum { ROOM = 1 << 15 }; // over half a second of what a device brings, on its way to the speakers
static float through[ROOM][2];
static atomic_ullong through_put;
static atomic_uint through_piece; // the most that came at once
static atomic_bool passing; // whether it goes there

void heard_put(const float *samples, uint32_t channels, uint32_t frames) {
    const uint64_t at = atomic_load_explicit(&written, memory_order_relaxed);
    for (uint32_t f = 0; f < frames; f++) {
        float sum = 0.0f;
        if (samples) for (uint32_t c = 0; c < channels; c++) sum += samples[f * channels + c];
        ring[(at + f) % RING] = channels ? sum / (float)channels : 0.0f;
        float *to = sides[(at + f) % RING];
        to[0] = samples ? samples[f * channels] : 0.0f, to[1] = samples ? samples[f * channels + (channels > 1)] : 0.0f;
    }
    atomic_store_explicit(&written, at + frames, memory_order_release);
    if (!atomic_load(&passing) || !channels) return;
    const uint64_t put = atomic_load_explicit(&through_put, memory_order_relaxed);
    for (uint32_t f = 0; f < frames; f++) {
        float *to = through[(put + f) % ROOM];
        to[0] = samples ? samples[f * channels] : 0.0f, to[1] = samples ? samples[f * channels + (channels > 1)] : 0.0f;
    }
    if (frames > atomic_load(&through_piece)) atomic_store(&through_piece, frames);
    atomic_store_explicit(&through_put, put + frames, memory_order_release);
}

void heard_rate(float rate) { atomic_store(&sample_rate, rate); }

float viz_audio_rate(void) { return atomic_load(&sample_rate); }

uint64_t viz_audio_read(float *out, size_t cap) {
    uint64_t end = atomic_load_explicit(&written, memory_order_acquire);
    const uint64_t late = atomic_load(&behind);
    end = end > late ? end - late : 0;
    fresh_count = 0;
    if (end <= consumed) return 0;
    // After a stall keep only the newest second or so, well clear of the samples being overwritten.
    if (end - consumed > RING / 4) consumed = end - RING / 4;
    uint64_t count = end - consumed;
    if (count > cap) count = cap;
    for (uint64_t i = 0; i < count; i++) out[i] = ring[(consumed + i) % RING];
    consumed += count;
    fresh_count = count < sizeof fresh / sizeof *fresh ? count : sizeof fresh / sizeof *fresh;
    memcpy(fresh, out + count - fresh_count, fresh_count * sizeof *fresh);
    if (atomic_load(&filters_set)) for (int f = 0; f < FILTERS; f++) filter_run(&for_visuals[f], seen[f], out, 1, count);
    return count;
}

uint32_t heard_since(uint64_t *at, float (*stereo)[2], uint32_t most) {
    const uint64_t put = atomic_load_explicit(&written, memory_order_acquire), late = atomic_load(&behind), end = put > late ? put - late : 0;
    // After a stall it goes on with the newest. Speakers that lag further behind all at once hold it up for a while.
    if (*at == 0 || end > *at + RING / 4) *at = end > 0 ? end : 1;
    if (end <= *at) return 0;
    const uint32_t count = end - *at < most ? (uint32_t)(end - *at) : most;
    for (uint32_t f = 0; f < count; f++) memcpy(stereo[f], sides[(*at + f) % RING], sizeof *stereo);
    *at += count;
    if (atomic_load(&filters_set)) {
        for (int f = 0; f < FILTERS; f++) {
            float to[PASSES];
            for (int i = 0; i < PASSES; i++) to[i] = atomic_load(&spoken[f][i]);
            filter_run(&for_others[f], to, stereo[0], 2, count);
        }
    }
    return count;
}

// The numbers a filter goes to, from its settings.
static void filter_aim(const float *s, float to[PASSES]) {
    enum { LOW_PASS, HIGH_PASS, BAND_PASS, NOTCH }; // in the order of FILTER_KINDS in sound.blood
    const float rate = viz_audio_rate(), loud = powf(10.0f, s[3] / 20.0f), k = 1.414f * exp2f(-4.5f * s[2]);
    to[0] = tanf(3.14159265f * fminf(fmaxf(s[1], 10.0f), rate * 0.45f) / rate);
    to[1] = k;
    const float mix[][3] = {[LOW_PASS] = {0, 0, 1}, [HIGH_PASS] = {1, -k, -1}, [BAND_PASS] = {0, k, 0}, [NOTCH] = {1, -k, 0}, {1, 0, 0}};
    for (int i = 0; i < 3; i++) to[2 + i] = mix[(int)s[0]][i] * loud;
}

static size_t voice_said(uint64_t voice, const float **samples);

uint64_t viz_audio_also(uint32_t ear, uint64_t voice, const float *filters, size_t count, float *out, size_t cap) {
    enum { MOST = 8 };
    static Filter all[VIZ_EARS - 1][MOST];
    const float *from = fresh;
    size_t frames = voice == UINT64_MAX ? fresh_count : voice_said(voice, &from);
    if (frames > cap) frames = cap;
    if (ear >= VIZ_EARS - 1) return 0;
    memcpy(out, from, frames * sizeof *out);
    for (size_t f = 0; f < MOST; f++) {
        float to[PASSES];
        memcpy(to, THROUGH, sizeof to);
        if (f * 6 + 6 <= count) filter_aim(filters + f * 6, to);
        filter_run(&all[ear][f], to, out, 1, frames);
    }
    return frames;
}

void viz_sound_filters(const float *all, size_t count) {
    for (size_t f = 0; f < FILTERS; f++) {
        float to[PASSES];
        memcpy(to, THROUGH, sizeof to);
        const float *s = f * 6 + 6 <= count ? all + f * 6 : NULL;
        if (s) filter_aim(s, to);
        for (int i = 0; i < PASSES; i++) {
            seen[f][i] = s && s[4] > 0.5f ? to[i] : THROUGH[i];
            atomic_store(&spoken[f][i], s && s[5] > 0.5f ? to[i] : THROUGH[i]);
        }
    }
    atomic_store(&filters_set, true);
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
static char speaking_on[256]; // the name of the output, empty for the one the system uses
static char reason[512]; // why there is nothing to play through
static atomic_bool plays = true, loops = true;
static _Atomic float loudness = 1.0f;
static _Atomic float room_kept; // frames of a device that wait for the speakers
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
    while (!atomic_load(&t->leave)) {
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

typedef struct Voice Voice;
static void talk(Voice *v);

#ifdef _WIN32
static DWORD WINAPI work(void *t) { play(t); return 0; }
static DWORD WINAPI work_voice(void *v) { talk(v); return 0; }
static bool detached(LPTHREAD_START_ROUTINE run, void *with) {
    const HANDLE thread = CreateThread(NULL, 0, run, with, 0, NULL);
    if (thread) CloseHandle(thread);
    return thread != NULL;
}
#else
static void *work(void *t) { play(t); return NULL; }
static void *work_voice(void *v) { talk(v); return NULL; }
static bool detached(void *(*run)(void *), void *with) {
    pthread_t thread;
    if (pthread_create(&thread, NULL, run, with) != 0) return false;
    pthread_detach(thread);
    return true;
}
#endif

// --- The sound of videos, and of what comes in live -----------------------------------------

// The picture leads: every frame says which second it is at, and the sound up to there is said. A thread decodes a second or
// two ahead of that, on a line through all repeats, each as long as the film.
enum { SAID_AHEAD = 1 << 17, SAID_BEHIND = 1 << 13, SAID_MOST = 1 << 13 };

struct Voice {
    uint64_t owner;
    uint8_t *path;
    size_t len;
    SongShape shape; // once it is READY
    atomic_int state;
    atomic_bool leave;
    bool live; // `path` is the name it comes in under, and `live_put` writes the frames
    atomic_uint live_rate, piece; // its rate, and the most of it that came at once
    double off; // how far what waits is from what should, evened out
    _Atomic double length; // of the film, 0 until that is known
    atomic_llong wanted; // the frame the picture is at
    atomic_llong from, to; // those that are there
    atomic_uint leaps; // odd while it goes elsewhere
    float frames[SAID_AHEAD][2];
    // Of the render thread
    double at, asked, owed;
    bool begun;
    float gain, stereo[SAID_MOST][2], mono[SAID_MOST];
    size_t said;
};

static _Atomic(Voice *) voices[VIZ_VOICES];
static atomic_int saying; // whether the render thread is in one
static atomic_uint main_voice; // the one Livebeat hears, counted from 1

static void talk(Voice *v) {
    Song *song = song_open(v->path, v->len, &v->shape);
    const uint32_t channels = song ? v->shape.channels : 1;
    float *piece = song ? malloc(PIECE * sizeof *piece * channels) : NULL;
    long long song_at = -1;
    atomic_store(&v->state, piece ? READY : BROKEN);
    while (!atomic_load(&v->leave)) {
        const double length = atomic_load(&v->length);
        const long long round = piece ? llround(length * v->shape.rate) : 0, wanted = atomic_load(&v->wanted);
        long long to = atomic_load(&v->to);
        if (round < 1) { nap(10); continue; }
        if (wanted < atomic_load(&v->from) || wanted > to) {
            atomic_fetch_add(&v->leaps, 1);
            atomic_store(&v->from, wanted);
            atomic_store(&v->to, to = wanted);
            atomic_fetch_add(&v->leaps, 1);
        }
        if (to - wanted > SAID_AHEAD - SAID_BEHIND - PIECE) { nap(10); continue; }
        const long long within = to % round;
        const size_t count = (size_t)(round - within < PIECE ? round - within : PIECE);
        // A film can be longer than its sound.
        const bool there = song_at == within || ((double)within < v->shape.seconds * v->shape.rate && song_seek(song, (double)within / v->shape.rate));
        const size_t got = there ? song_read(song, piece, count) : 0;
        song_at = there ? within + (long long)count : -1;
        const long long first = to + (long long)count - SAID_AHEAD;
        if (first > atomic_load(&v->from)) atomic_store(&v->from, first);
        for (size_t f = 0; f < count; f++) {
            float *into = v->frames[(to + (long long)f) % SAID_AHEAD], sum = 0.0f;
            const float *s = piece + f * channels;
            if (f >= got) into[0] = into[1] = 0.0f;
            else if (channels == 2) into[0] = s[0], into[1] = s[1];
            else {
                for (uint32_t c = 0; c < channels; c++) sum += s[c];
                into[0] = into[1] = sum / (float)channels;
            }
        }
        atomic_store(&v->to, to + (long long)count);
    }
    free(piece);
    if (song) song_close(song);
    free(v->path);
    free(v);
}

void live_put(const char *name, const float *samples, size_t stride, uint32_t channels, uint32_t frames, uint32_t rate) {
    if (channels == 0 || rate == 0 || frames > SAID_AHEAD / 8) return;
    const size_t len = strlen(name);
    const float *left = samples, *right = (const float *)((const uint8_t *)samples + (channels > 1 ? stride : 0));
    atomic_fetch_add(&saying, 1);
    for (int i = 0; i < VIZ_VOICES; i++) {
        Voice *v = atomic_load(&voices[i]);
        if (!v || !v->live || v->len != len || memcmp(v->path, name, len) != 0) continue;
        if (atomic_exchange(&v->live_rate, rate) != rate) atomic_store(&v->piece, 0);
        if (frames > atomic_load(&v->piece)) atomic_store(&v->piece, frames);
        const long long to = atomic_load(&v->to);
        for (uint32_t f = 0; f < frames; f++) {
            float *into = v->frames[(to + f) % SAID_AHEAD];
            into[0] = left[f], into[1] = right[f];
        }
        atomic_store(&v->to, to + frames);
    }
    atomic_fetch_sub(&saying, 1);
}

// Says what came in live. The one who sends it has a clock of his own, so a little more or less of it goes out with every
// frame, by as much as it takes to keep just enough waiting. Every sample goes out once.
static size_t say_live(Voice *v, float seconds) {
    const unsigned came = atomic_load(&v->live_rate);
    const double rate = came ? came : viz_audio_rate();
    if (came && v->shape.rate != rate) {
        v->shape = (SongShape){.rate = rate, .channels = 2};
        v->begun = false;
        atomic_store(&v->state, READY);
    }
    const long long to = atomic_load(&v->to);
    // A piece, as much as goes out with a frame, and a few thousandths of a second for when one of them is late.
    const double kept = atomic_load(&v->piece) + fmin(seconds, 0.05) * rate + 0.005 * rate;
    double waiting = (double)to - v->at;
    if (!v->begun || waiting > kept + 0.2 * rate) {
        v->begun = came && to > 0 && waiting >= kept;
        if (v->begun) v->at = (double)to - kept, waiting = kept;
        v->off = 0.0;
        v->gain = 0.0f;
    }
    v->off += (waiting - kept - v->off) * fmin(seconds / 0.5, 1.0);
    v->owed += fminf(seconds, 1.0f) * rate * (v->begun ? 1.0 + fmin(fmax(v->off / rate * 0.2, -0.004), 0.004) : 1.0);
    const size_t count = (size_t)fmin(floor(v->owed), SAID_MOST);
    v->owed = fmin(v->owed - (double)count, 1.0);
    // Too little came in time. It starts over once enough waits again.
    if (v->begun && waiting < (double)count) v->begun = false;
    if (!v->begun) {
        memset(v->stereo, 0, count * sizeof *v->stereo);
        return count;
    }
    for (size_t f = 0; f < count; f++) {
        const float *from = v->frames[((long long)v->at + (long long)f) % SAID_AHEAD];
        v->gain += (1.0f - v->gain) * (1.0f / 128.0f); // or it would click
        for (int c = 0; c < 2; c++) v->stereo[f][c] = from[c] * v->gain;
    }
    v->at += (double)count;
    return count;
}

// Hands on what is in `stereo`. Call it last.
static void said(Voice *v, uint64_t voice, size_t count) {
    for (size_t f = 0; f < count; f++) v->mono[f] = (v->stereo[f][0] + v->stereo[f][1]) * 0.5f;
    v->said = count;
    if (atomic_load(&main_voice) == voice + 1) heard_put(v->stereo[0], 2, (uint32_t)count);
    atomic_fetch_sub(&saying, 1);
}

void viz_voice_say(uint64_t voice, double place, double length, float seconds) {
    if (voice >= VIZ_VOICES || !isfinite(place) || place < 0.0) return;
    atomic_fetch_add(&saying, 1);
    Voice *v = atomic_load(&voices[voice]);
    if (!v) { atomic_fetch_sub(&saying, 1); return; }
    if (v->live) return said(v, voice, say_live(v, seconds));
    atomic_store(&v->length, length);
    const bool ready = atomic_load(&v->state) == READY;
    const double rate = viz_audio_rate(), own = ready ? v->shape.rate : rate, ratio = own / rate;
    v->owed += fminf(seconds, 1.0f) * rate;
    const size_t count = (size_t)fmin(floor(v->owed), SAID_MOST);
    v->owed = fmin(v->owed - (double)count, 1.0);
    const double asked = place * own, even = (double)count * ratio;
    double go = asked - v->at;
    // At its own speed every sample counts, however the frames are spread.
    if (fabs(asked - v->asked - even) < 2.0 && fabs(go - even) < 0.02 * own) go = even;
    // It stands still, goes back, or went elsewhere: that is silence.
    const bool runs = ready && v->begun && count > 0 && go > 0.0 && go < 0.25 * own + 8.0 * even;
    if (!runs) v->at = floor(asked);
    const double begins = v->at, step = runs ? go / (double)count : 0.0;
    if (runs) v->at += go;
    // Backwards nothing is decoded over and over.
    if (ready && (asked >= v->asked || !v->begun || asked < v->asked - own)) atomic_store(&v->wanted, (long long)begins);
    v->asked = asked;
    v->begun = ready;
    const unsigned leaps = atomic_load(&v->leaps);
    const bool there = runs && leaps % 2 == 0 && (long long)begins >= atomic_load(&v->from) && (long long)(begins + go) + 1 < atomic_load(&v->to);
    if (!there) v->gain = 0.0f;
    for (size_t f = 0; f < count; f++) {
        float *out = v->stereo[f];
        out[0] = out[1] = 0.0f;
        if (!there) continue;
        const double at = begins + step * (double)f, whole = floor(at);
        const float part = (float)(at - whole), *a = v->frames[(long long)whole % SAID_AHEAD], *b = v->frames[((long long)whole + 1) % SAID_AHEAD];
        v->gain += (1.0f - v->gain) * (1.0f / 128.0f); // or it would click
        for (int c = 0; c < 2; c++) out[c] = (a[c] + (b[c] - a[c]) * part) * v->gain;
    }
    // What was there may have been written over meanwhile.
    if (there && (atomic_load(&v->leaps) != leaps || (long long)begins < atomic_load(&v->from))) memset(v->stereo, 0, count * sizeof *v->stereo);
    said(v, voice, count);
}

// What a voice said last.
static size_t voice_said(uint64_t voice, const float **samples) {
    static float kept[SAID_MOST];
    size_t count = 0;
    atomic_fetch_add(&saying, 1);
    const Voice *v = voice < VIZ_VOICES ? atomic_load(&voices[voice]) : NULL;
    if (v) memcpy(kept, v->mono, (count = v->said) * sizeof *kept);
    atomic_fetch_sub(&saying, 1);
    *samples = kept;
    return count;
}

static void quiet_voices(void) { while (atomic_load(&saying) > 0) nap(1); }

uint64_t viz_voice_open(uint64_t owner, const uint8_t *path, size_t len, uint32_t live) {
    uint64_t slot = UINT64_MAX;
    if (viz_is_preview()) return slot;
    for (uint64_t i = VIZ_VOICES; i-- > 0;) {
        const Voice *v = atomic_load(&voices[i]);
        if (v && v->owner == owner && v->len == len && memcmp(v->path, path, len) == 0) return i;
        if (!v) slot = i;
    }
    if (slot == UINT64_MAX) {
        viz_fail("%d videos and live pictures are heard already; unplug the sound of one first", VIZ_VOICES);
        return slot;
    }
    Voice *v = calloc(1, sizeof *v);
    if (!v || !(v->path = malloc(len + 1))) {
        free(v);
        viz_fail("out of memory");
        return UINT64_MAX;
    }
    memcpy(v->path, path, len);
    v->len = len;
    v->owner = owner;
    v->live = live != 0;
    if (!live && !detached(work_voice, v)) {
        free(v->path);
        free(v);
        viz_fail("could not start decoding");
        return UINT64_MAX;
    }
    atomic_store(&voices[slot], v);
    return slot;
}

void viz_voice_keep(uint64_t kept) {
    for (int i = 0; i < VIZ_VOICES; i++) {
        if (kept >> i & 1) continue;
        Voice *v = atomic_exchange(&voices[i], NULL);
        if (!v) continue;
        quiet_voices();
        if (!v->live) { atomic_store(&v->leave, true); continue; } // its own thread frees it
        free(v->path);
        free(v);
    }
}

void viz_voice_main(uint64_t voice) {
    const unsigned now = voice < VIZ_VOICES ? (unsigned)voice + 1 : 0;
    const Voice *v = now ? atomic_load(&voices[voice]) : NULL;
    if (v && atomic_load(&v->state) == READY && viz_audio_rate() != (float)v->shape.rate) heard_rate((float)v->shape.rate);
    if (atomic_exchange(&main_voice, now) != now) quiet_voices();
}

uint64_t viz_voice_broken(uint64_t voice) {
    const Voice *v = voice < VIZ_VOICES ? atomic_load(&voices[voice]) : NULL;
    return v && atomic_load(&v->state) == BROKEN;
}

// --- Passing a device on ------------------------------------------------------------------

// Two devices never run at quite the same speed. So this reads a little faster or slower than it is written, by as much as
// it takes to keep just enough waiting, and works out what is between the samples.
enum { TAPS = 16, PHASES = 256 };
static float between[PHASES + 1][TAPS]; // made by the window's thread before the speakers start
static double through_at, through_off; // where it reads, and how far that is from where it should, evened out
static bool through_on;
static uint32_t asked_most;

static void make_between(void) {
    if (between[0][TAPS / 2 - 1] != 0.0f) return;
    for (int p = 0; p <= PHASES; p++) {
        double sum = 0.0, all[TAPS];
        for (int i = 0; i < TAPS; i++) {
            const double x = i - (TAPS / 2 - 1) - (double)p / PHASES, w = x / (TAPS / 2);
            const double window = fabs(w) < 1.0 ? 0.42 + 0.5 * cos(3.14159265358979 * w) + 0.08 * cos(2.0 * 3.14159265358979 * w) : 0.0;
            all[i] = (fabs(x) < 1e-9 ? 1.0 : sin(3.14159265358979 * x) / (3.14159265358979 * x)) * window;
            sum += all[i];
        }
        for (int i = 0; i < TAPS; i++) between[p][i] = (float)(all[i] / sum);
    }
}

static void pass_on(float *stereo, uint32_t frames) {
    const uint64_t put = atomic_load_explicit(&through_put, memory_order_acquire);
    const double rate = viz_audio_rate();
    if (frames > asked_most) asked_most = frames;
    // One piece of each side, and a few thousandths of a second for when one of them is late.
    const double kept = fmin(atomic_load(&through_piece) + asked_most + TAPS + 0.004 * rate, ROOM / 2), waiting = (double)put - through_at;
    atomic_store(&room_kept, (float)kept);
    if (!through_on || waiting > kept + 0.2 * rate || waiting > ROOM - 2048) {
        if (!through_on && (double)put - through_at < kept) {
            memset(stereo, 0, frames * 2 * sizeof *stereo);
            return;
        }
        through_on = true;
        through_at = (double)put - kept;
        through_off = 0.0;
        opened = 0.0f;
    }
    through_off += ((double)put - through_at - kept - through_off) * fmin(frames / rate / 0.5, 1.0);
    const double step = 1.0 + fmin(fmax(through_off / rate * 0.2, -0.004), 0.004);
    for (uint32_t f = 0; f < frames; f++) {
        float out[2] = {0.0f, 0.0f};
        const uint64_t whole = (uint64_t)through_at;
        if (through_on && whole + TAPS / 2 < put) {
            const double phase = (through_at - (double)whole) * PHASES;
            const int p = (int)phase;
            const float part = (float)(phase - p), *a = between[p], *b = between[p + 1];
            for (int i = 0; i < TAPS; i++) {
                const float *from = through[(whole + (uint64_t)i - (TAPS / 2 - 1)) % ROOM], share = a[i] + (b[i] - a[i]) * part;
                out[0] += from[0] * share, out[1] += from[1] * share;
            }
            through_at += step;
            opened += (1.0f - opened) * (1.0f / 256.0f);
        } else if (through_on) {
            // The device stopped. It starts over once enough waits again.
            through_on = false;
            through_at = (double)put;
        }
        stereo[f * 2] = out[0] * opened, stereo[f * 2 + 1] = out[1] * opened;
    }
}

static void play_file(float *stereo, uint32_t frames) {
    Track *t = atomic_load(&current);
    uint32_t n = 0;
    float heard[256][2];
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
    const float step = 1.0f / 256.0f;
    for (uint32_t f = 0; f < frames; f++) {
        float left = 0.0f, right = 0.0f;
        opened += ((on ? 1.0f : 0.0f) - opened) * step; // fades, or a pause would click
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
        stereo[f * 2] = left, stereo[f * 2 + 1] = right;
        // The visuals see all of it, however softly it plays.
        heard[n][0] = left, heard[n++][1] = right;
        if (n == 256 || f + 1 == frames) heard_put(heard[0], 2, n), n = 0;
    }
    if (t) {
        atomic_store(&t->place, place);
        atomic_store(&t->marks_taken, at);
        atomic_store(&t->taken, taken);
    }
}

void speaker_fill(float *stereo, uint32_t frames) {
    atomic_fetch_add(&filling, 1);
    if (atomic_load(&passing)) pass_on(stereo, frames);
    else play_file(stereo, frames);
    const float loud = atomic_load(&loudness);
    for (uint32_t f = 0; f < frames; f++) {
        heard_loud += (loud - heard_loud) * (1.0f / 256.0f);
        stereo[f * 2] *= heard_loud, stereo[f * 2 + 1] *= heard_loud;
    }
    if (atomic_load(&filters_set)) {
        for (int f = 0; f < FILTERS; f++) {
            float to[PASSES];
            for (int i = 0; i < PASSES; i++) to[i] = atomic_load(&spoken[f][i]);
            filter_run(&for_ears[f], to, stereo, 2, frames);
        }
        for (uint32_t i = 0; i < frames * 2; i++) stereo[i] = fminf(fmaxf(stereo[i], -1.0f), 1.0f);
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
    atomic_store(&passing, false);
    atomic_store(&behind, 0);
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
    if (!detached(work, t)) {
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
    if (state == READY) {
        out[0] = (float)fmin(atomic_load(&t->place), t->shape.seconds);
        out[1] = (float)t->shape.seconds;
        // How long a file says it is can be a little off.
        if (count > 2) out[2] = atomic_load(&t->ended) && !atomic_load(&loops) && atomic_load(&t->taken) >= atomic_load(&t->put);
    }
    if (state != BROKEN) return 0;
    const size_t len = strlen(t->problem);
    memcpy(problem, t->problem, len < cap ? len : cap);
    return len < cap ? len : cap;
}

static void remember_reason(void) {
    const uint64_t len = viz_last_error((uint8_t *)reason, sizeof reason - 1);
    reason[len < sizeof reason ? len : sizeof reason - 1] = 0;
}

uint64_t viz_speaker_tend(uint32_t passes, const uint8_t *name, size_t name_len, uint8_t *problem, size_t cap) {
    static time_t looked;
    static double lagged;
    static bool went_through;
    char on[sizeof speaking_on];
    snprintf(on, sizeof on, "%.*s", (int)(name_len < sizeof on ? name_len : sizeof on - 1), (const char *)name);
    Track *t = atomic_load(&current);
    // Only once a file is open its rate is known, which may be another one than that of the last file.
    if (t && atomic_load(&t->state) == OPENING) return 0;
    const bool goes_through = !t && passes;
    const double rate = t ? atomic_load(&t->state) == READY ? t->shape.rate : 0.0 : goes_through ? viz_audio_rate() : 0.0;
    const bool changed = strcmp(on, speaking_on) != 0 || rate != speaking_at || goes_through != went_through;
    const bool look = looked != time(NULL);
    if (speaking && (changed || (look && speaker_lost()))) hush();
    // The system may have changed over to an output the input hears.
    if (goes_through && (look || changed) && speaker_loops(on)) {
        remember_reason();
        hush();
    } else if (rate > 0.0 && !speaking && (look || changed)) {
        make_between();
        through_on = false, through_at = (double)atomic_load(&through_put), asked_most = 0, lagged = -1.0;
        atomic_store(&through_piece, 0);
        atomic_store(&passing, goes_through);
        reason[0] = 0;
        if ((speaking = speaker_open(rate, on))) {
            if (t) heard_rate((float)rate);
        } else {
            remember_reason();
            hush();
        }
    }
    memcpy(speaking_on, on, sizeof on);
    speaking_at = rate;
    went_through = goes_through;
    if (speaking && (look || lagged < 0.0)) {
        // Wireless speakers lag behind by seconds.
        const double lag = speaker_delay(), all = lag + (goes_through ? atomic_load(&room_kept) / rate : 0.0);
        if (lag >= 0.0 && fabs(all - lagged) > 0.005) atomic_store(&behind, (unsigned)fmin((lagged = all) * rate, RING / 2));
    }
    if (look) looked = time(NULL);
    if (speaking || !(rate > 0.0)) return 0;
    const size_t len = strlen(reason);
    memcpy(problem, reason, len < cap ? len : cap);
    return len < cap ? len : cap;
}
