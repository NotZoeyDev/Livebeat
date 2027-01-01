// MIDI and OSC input. Every knob, pad or address that was ever moved is a control with a key, such
// as "midi 1 cc 74" or "osc /1/fader1", and a value from 0 to 1. The twin of ../mac/control.m; keep the keys and the
// reading of OSC the same in both.
#include "win.h"

#include <math.h>
#include <mmsystem.h>
#include <process.h>
#include <stdatomic.h>
#include <stdio.h>
#include <ws2tcpip.h>

enum { MAX_CONTROLS = 1024, KEY = 128, QUEUE = 256 };

static SRWLOCK lock = SRWLOCK_INIT; // guards the tables below
static struct { char key[KEY], from[KEY]; float value, peak; } controls[MAX_CONTROLS]; // `from` is the MIDI device
static uint32_t control_count;
static int touched = -1;
static struct { char address[KEY]; float value; } queue[QUEUE]; // for the app itself, "/livebeat/..."
static uint32_t queued;

static int find(const char *key) {
    for (uint32_t i = 0; i < control_count; i++) {
        if (strcmp(controls[i].key, key) == 0) return (int)i;
    }
    if (control_count == MAX_CONTROLS || strlen(key) >= KEY) return -1;
    strcpy_s(controls[control_count].key, KEY, key);
    return (int)control_count++;
}

enum { MAX_INPUTS = 32, NAMES = MAX_INPUTS * 100 };
static char sources[MAX_INPUTS][KEY]; // the names of the MIDI inputs

// `source` is the place in `sources` from 1, or 0 for OSC.
static void move(const char *key, float value, size_t source) {
    AcquireSRWLockExclusive(&lock);
    int i = find(key);
    if (i >= 0) {
        if (source > 0) strcpy_s(controls[i].from, KEY, sources[source - 1]);
        controls[i].value = value;
        controls[i].peak = MAX(controls[i].peak, value);
        // Letting go of a pad is not touching it.
        if (value > 0.0f || !strstr(key, " note ")) touched = i;
    }
    ReleaseSRWLockExclusive(&lock);
}

uint64_t viz_control(const uint8_t *key, size_t key_len) {
    char text[KEY];
    if (key_len >= KEY) return UINT64_MAX;
    memcpy(text, key, key_len);
    text[key_len] = 0;
    AcquireSRWLockExclusive(&lock);
    int i = find(text);
    ReleaseSRWLockExclusive(&lock);
    return i < 0 ? UINT64_MAX : (uint64_t)i;
}

uint64_t viz_controls_read(float *out, size_t cap) {
    AcquireSRWLockExclusive(&lock);
    size_t count = MIN(control_count, cap);
    for (size_t i = 0; i < count; i++) {
        // A tap shorter than one frame must still be seen once.
        out[i] = controls[i].peak;
        controls[i].peak = controls[i].value;
    }
    ReleaseSRWLockExclusive(&lock);
    return count;
}

uint64_t viz_control_touched(uint8_t *out, size_t cap) {
    AcquireSRWLockExclusive(&lock);
    size_t len = touched < 0 ? 0 : strlen(controls[touched].key);
    if (len <= cap && len > 0) memcpy(out, controls[touched].key, len);
    touched = -1;
    ReleaseSRWLockExclusive(&lock);
    return len <= cap ? len : 0;
}

uint64_t viz_control_from(uint64_t place, uint8_t *out, size_t cap) {
    AcquireSRWLockExclusive(&lock);
    const size_t len = place < control_count ? MIN(strlen(controls[place].from), cap) : 0;
    memcpy(out, controls[place < control_count ? place : 0].from, len);
    ReleaseSRWLockExclusive(&lock);
    return len;
}

// --- MIDI ---------------------------------------------------------------------------------

static SRWLOCK midi_lock = SRWLOCK_INIT; // guards the two texts below
static char midi_names[NAMES];
static char midi_problem[256];
static atomic_bool outputs_changed; // those that are open may be others now

static void hear_midi(uint32_t status, uint32_t a, uint32_t b, size_t source) {
    const uint32_t channel = (status & 0xF) + 1;
    char key[KEY];
    switch (status >> 4) {
        case 0x8:
        case 0x9:
            snprintf(key, sizeof key, "midi %u note %u", channel, a);
            move(key, status >> 4 == 0x9 ? b / 127.0f : 0.0f, source);
            break;
        case 0xB:
            snprintf(key, sizeof key, "midi %u cc %u", channel, a);
            move(key, b / 127.0f, source);
            break;
        case 0xE:
            snprintf(key, sizeof key, "midi %u bend", channel);
            move(key, (float)(b << 7 | a) / 16383.0f, source);
            break;
        default: break;
    }
}

static void CALLBACK on_midi(HMIDIIN input, UINT what, DWORD_PTR context, DWORD_PTR message, DWORD_PTR time) {
    if (what == MIM_DATA) hear_midi(message & 0xFF, message >> 8 & 0x7F, message >> 16 & 0x7F, (size_t)context);
}

static UINT list_midi(char names[NAMES]) {
    const UINT count = MIN(midiInGetNumDevs(), MAX_INPUTS);
    size_t used = 0;
    names[0] = 0;
    for (UINT i = 0; i < count; i++) {
        MIDIINCAPSW about;
        char name[3 * MAXPNAMELEN] = "?";
        if (midiInGetDevCapsW(i, &about, sizeof about) == MMSYSERR_NOERROR) WideCharToMultiByte(CP_UTF8, 0, about.szPname, -1, name, sizeof name, NULL, NULL);
        used += (size_t)snprintf(names + used, NAMES - used, "%s%s", i ? "\n" : "", name);
        if (used >= NAMES) break;
    }
    return count;
}

// Keeps what the inputs are called, for who moved what.
static void name_sources(const char *names) {
    AcquireSRWLockExclusive(&lock);
    for (size_t i = 0; i < MAX_INPUTS; i++) {
        const size_t len = strcspn(names, "\n");
        snprintf(sources[i], KEY, "%.*s", (int)MIN(len, KEY - 1), names);
        names += len + (names[len] == '\n');
    }
    ReleaseSRWLockExclusive(&lock);
}

// Opens every input there is, and all of them anew when one comes or goes, as Windows counts them anew too.
static void run_midi(void *unused) {
    SetThreadDescription(GetCurrentThread(), L"livebeat midi");
    HMIDIIN open[MAX_INPUTS] = {0};
    static char last[NAMES], names[NAMES];
    bool refused = false;
    for (bool first = true;; first = false, Sleep(1000)) {
        const UINT count = list_midi(names);
        if (!first && !refused && strcmp(names, last) == 0) continue;
        const bool changed = first || strcmp(names, last) != 0;
        strcpy_s(last, sizeof last, names);
        for (UINT i = 0; changed && i < MAX_INPUTS; i++) {
            if (!open[i]) continue;
            midiInReset(open[i]);
            midiInClose(open[i]);
            open[i] = NULL;
        }
        if (changed) {
            name_sources(names);
            atomic_store(&outputs_changed, true);
        }
        char problem[sizeof midi_problem] = {0};
        refused = false;
        for (UINT i = 0; i < count; i++) {
            if (open[i]) continue;
            MMRESULT result = midiInOpen(&open[i], i, (DWORD_PTR)on_midi, i + 1, CALLBACK_FUNCTION);
            if (result == MMSYSERR_NOERROR) {
                midiInStart(open[i]);
                continue;
            }
            open[i] = NULL;
            refused = true;
            MIDIINCAPSW about = {0};
            midiInGetDevCapsW(i, &about, sizeof about);
            if (result == MMSYSERR_ALLOCATED || result == MMSYSERR_NOMEM) snprintf(problem, sizeof problem, "another app holds the MIDI input %ls; close it there", about.szPname);
            else snprintf(problem, sizeof problem, "the MIDI input %ls is not ready, trying again (error %u)", about.szPname, result);
        }
        AcquireSRWLockExclusive(&midi_lock);
        strcpy_s(midi_names, sizeof midi_names, names);
        strcpy_s(midi_problem, sizeof midi_problem, problem);
        ReleaseSRWLockExclusive(&midi_lock);
    }
}

uint64_t viz_midi_start(void) {
    static bool started;
    if (!started && !(started = _beginthread(run_midi, 0, NULL) != (uintptr_t)-1)) {
        viz_fail("MIDI is not available");
        return 0;
    }
    AcquireSRWLockShared(&midi_lock);
    const bool fine = !midi_problem[0];
    if (!fine) viz_fail("%s", midi_problem);
    ReleaseSRWLockShared(&midi_lock);
    return fine;
}

// Opens the way back to the device whose input has that name. Most are called the same; of a device with several ports
// the later ones are `MIDIIN2 (Name)` and `MIDIOUT2 (Name)`.
static HMIDIOUT open_output(const char *device) {
    char wanted[KEY + 1];
    if (strncmp(device, "MIDIIN", 6) == 0) snprintf(wanted, sizeof wanted, "MIDIOUT%s", device + 6);
    else snprintf(wanted, sizeof wanted, "%s", device);
    const UINT count = midiOutGetNumDevs();
    for (UINT i = 0; i < count; i++) {
        MIDIOUTCAPSW about;
        char name[3 * MAXPNAMELEN] = {0};
        if (midiOutGetDevCapsW(i, &about, sizeof about) != MMSYSERR_NOERROR) continue;
        WideCharToMultiByte(CP_UTF8, 0, about.szPname, -1, name, sizeof name, NULL, NULL);
        // A name has room for 31 letters, so the longer `MIDIOUT` can lose its last one.
        if (strcmp(name, wanted) != 0 && !(wcslen(about.szPname) == MAXPNAMELEN - 1 && strncmp(name, wanted, strlen(name)) == 0)) continue;
        HMIDIOUT out = NULL;
        if (midiOutOpen(&out, i, 0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR) return out;
    }
    return NULL;
}

uint64_t viz_midi_send(const uint8_t *device, size_t device_len, uint32_t message) {
    static struct { char name[KEY]; HMIDIOUT out; } outputs[8];
    if (device_len == 0 || device_len >= KEY) return 0;
    char name[KEY];
    memcpy(name, device, device_len);
    name[device_len] = 0;
    if (atomic_exchange(&outputs_changed, false)) {
        for (size_t i = 0; i < COUNT(outputs); i++) {
            if (outputs[i].out) midiOutClose(outputs[i].out);
            outputs[i].out = NULL;
        }
    }
    size_t at = 0;
    while (at < COUNT(outputs) && !(outputs[at].out && strcmp(outputs[at].name, name) == 0)) at++;
    if (at == COUNT(outputs)) {
        for (at = 0; at < COUNT(outputs) && outputs[at].out; at++) { }
        if (at == COUNT(outputs) || !(outputs[at].out = open_output(name))) return 0;
        strcpy_s(outputs[at].name, KEY, name);
    }
    if (midiOutShortMsg(outputs[at].out, message & 0xFFFFFF) == MMSYSERR_NOERROR) return 1;
    midiOutClose(outputs[at].out);
    outputs[at].out = NULL;
    return 0;
}

uint64_t viz_midi_inputs(uint8_t *out, size_t cap) {
    AcquireSRWLockShared(&midi_lock);
    const size_t len = give_text(midi_names, out, cap);
    ReleaseSRWLockShared(&midi_lock);
    return len;
}

// --- OSC ----------------------------------------------------------------------------------

static void hear_osc(const char *address, float value) {
    if (strncmp(address, "/livebeat/", 10) != 0) {
        char key[KEY];
        if (snprintf(key, sizeof key, "osc %s", address) < KEY) move(key, value, 0);
        return;
    }
    AcquireSRWLockExclusive(&lock);
    uint32_t i = 0;
    while (i < queued && strcmp(queue[i].address, address) != 0) i++;
    // Only the newest value of a fader matters.
    if (i < QUEUE && strlen(address) < KEY) {
        if (i == queued) queued++;
        strcpy_s(queue[i].address, KEY, address);
        queue[i].value = value;
    }
    ReleaseSRWLockExclusive(&lock);
}

static uint32_t big_endian(const uint8_t *at) { return (uint32_t)at[0] << 24 | (uint32_t)at[1] << 16 | (uint32_t)at[2] << 8 | at[3]; }

// The length of a zero-terminated string padded to four bytes, 0 when it runs past the end.
static size_t padded(const uint8_t *data, size_t len) {
    size_t n = strnlen((const char *)data, len);
    size_t whole = (n / 4 + 1) * 4;
    return n == len || whole > len ? 0 : whole;
}

// Anything on the network can send this, so every length is checked.
static void read_osc(const uint8_t *data, size_t len, int depth) {
    if (len >= 16 && memcmp(data, "#bundle", 8) == 0) {
        for (size_t at = 16; depth < 4 && at + 4 <= len;) {
            size_t size = big_endian(data + at);
            at += 4;
            if (size > len - at) return;
            read_osc(data + at, size, depth + 1);
            at += size;
        }
        return;
    }
    size_t address = len > 0 && data[0] == '/' ? padded(data, len) : 0;
    if (address == 0) return;
    float value = 1.0f; // a button that sends no number was pressed
    if (address < len && data[address] == ',') {
        const char *types = (const char *)data + address + 1;
        size_t at = padded(data + address, len - address);
        if (at == 0) return;
        at += address;
        bool found = false;
        for (; *types && !found; types++) {
            size_t size = *types == 'f' || *types == 'i' ? 4 : *types == 'd' || *types == 'h' ? 8 : 0;
            if (size > len - at) return;
            uint64_t both = size == 8 ? (uint64_t)big_endian(data + at) << 32 | big_endian(data + at + 4) : 0;
            uint32_t bits = size == 4 ? big_endian(data + at) : 0;
            double real;
            found = true;
            switch (*types) {
                case 'f': memcpy(&value, &bits, 4); break;
                case 'i': value = (float)(int32_t)bits; break;
                case 'd': memcpy(&real, &both, 8); value = (float)real; break;
                case 'h': value = (float)(int64_t)both; break;
                case 'T': value = 1.0f; break;
                case 'F': value = 0.0f; break;
                case 's': {
                    size_t skip = padded(data + at, len - at);
                    if (skip == 0) return;
                    at += skip;
                    found = false;
                    break;
                }
                default: return;
            }
            at += size;
        }
    }
    if (isfinite(value)) hear_osc((const char *)data, value);
}

static _Atomic(SOCKET) osc_at = INVALID_SOCKET; // where OSC comes in, and the thread closes the one before

static void run_osc(void *context) {
    (void)context;
    SetThreadDescription(GetCurrentThread(), L"livebeat osc");
    SOCKET from = atomic_load(&osc_at);
    static uint8_t packet[65536];
    for (;;) {
        const SOCKET now = atomic_load(&osc_at);
        if (now != from) closesocket(from), from = now;
        const int len = recv(from, (char *)packet, sizeof packet, 0); // comes back now and then, see viz_osc_start
        if (len > 0) read_osc(packet, (size_t)len, 0);
        else if (len < 0 && WSAGetLastError() == WSAENOTSOCK) return;
    }
}

uint64_t viz_osc_start(uint32_t number) {
    static bool started;
    static uint32_t bound;
    if (started && bound == number) return 1;
    WSADATA about;
    const int refused = WSAStartup(MAKEWORD(2, 2), &about);
    const SOCKET at = refused ? INVALID_SOCKET : socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in place = {.sin_family = AF_INET, .sin_port = htons((uint16_t)number), .sin_addr.s_addr = INADDR_ANY};
    BOOL alone = TRUE, no_resets = FALSE;
    DWORD unused, wait = 250;
    if (at != INVALID_SOCKET) {
        setsockopt(at, SOL_SOCKET, SO_RCVTIMEO, (const char *)&wait, sizeof wait);
        setsockopt(at, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&alone, sizeof alone);
        WSAIoctl(at, _WSAIOW(IOC_VENDOR, 12), &no_resets, sizeof no_resets, NULL, 0, &unused, NULL, NULL); // SIO_UDP_CONNRESET
    }
    if (at == INVALID_SOCKET || number > 65535 || bind(at, (struct sockaddr *)&place, sizeof place) != 0) {
        viz_fail("could not listen for OSC on port %u: %s", number, what_failed(HRESULT_FROM_WIN32((DWORD)WSAGetLastError())));
        if (at != INVALID_SOCKET) closesocket(at);
        return 0;
    }
    atomic_store(&osc_at, at);
    bound = number;
    if (started) return 1;
    if (_beginthread(run_osc, 0, NULL) == (uintptr_t)-1) {
        viz_fail("could not listen for OSC");
        closesocket(at);
        return 0;
    }
    return started = true;
}

uint64_t viz_osc_take(uint8_t *out, size_t cap, float *value, size_t value_cap) {
    AcquireSRWLockExclusive(&lock);
    size_t len = 0;
    if (queued > 0 && value_cap > 0) {
        queued--;
        len = MIN(strlen(queue[queued].address), cap);
        memcpy(out, queue[queued].address, len);
        value[0] = queue[queued].value;
    }
    ReleaseSRWLockExclusive(&lock);
    return len;
}
