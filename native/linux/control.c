// MIDI and OSC input. Every knob, pad or address that was ever moved is a control with a key, such
// as "midi 1 cc 74" or "osc /1/fader1", and a value from 0 to 1. The twin of ../mac/control.m and ../win/control.c; keep
// the keys and the reading of OSC the same in all.
#include "linux.h"

#include <stdatomic.h>
#include <alsa/asoundlib.h>
#include <errno.h>
#include <math.h>
#include <netinet/in.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

enum { MAX_CONTROLS = 1024, KEY = 128, QUEUE = 256 };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER; // guards the tables below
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
    strcpy(controls[control_count].key, key);
    return (int)control_count++;
}

// `from` is the MIDI device, or NULL for OSC.
static void move(const char *key, float value, const char *from) {
    pthread_mutex_lock(&lock);
    int i = find(key);
    if (i >= 0) {
        if (from) snprintf(controls[i].from, KEY, "%s", from);
        controls[i].value = value;
        controls[i].peak = MAX(controls[i].peak, value);
        // Letting go of a pad is not touching it.
        if (value > 0.0f || !strstr(key, " note ")) touched = i;
    }
    pthread_mutex_unlock(&lock);
}

uint64_t viz_control(const uint8_t *key, size_t key_len) {
    char text[KEY];
    if (key_len >= KEY) return UINT64_MAX;
    memcpy(text, key, key_len);
    text[key_len] = 0;
    pthread_mutex_lock(&lock);
    int i = find(text);
    pthread_mutex_unlock(&lock);
    return i < 0 ? UINT64_MAX : (uint64_t)i;
}

uint64_t viz_controls_read(float *out, size_t cap) {
    pthread_mutex_lock(&lock);
    size_t count = MIN(control_count, cap);
    for (size_t i = 0; i < count; i++) {
        // A tap shorter than one frame must still be seen once.
        out[i] = controls[i].peak;
        controls[i].peak = controls[i].value;
    }
    pthread_mutex_unlock(&lock);
    return count;
}

uint64_t viz_control_touched(uint8_t *out, size_t cap) {
    pthread_mutex_lock(&lock);
    size_t len = touched < 0 ? 0 : strlen(controls[touched].key);
    if (len <= cap && len > 0) memcpy(out, controls[touched].key, len);
    touched = -1;
    pthread_mutex_unlock(&lock);
    return len <= cap ? len : 0;
}

uint64_t viz_control_from(uint64_t place, uint8_t *out, size_t cap) {
    pthread_mutex_lock(&lock);
    const size_t len = place < control_count ? MIN(strlen(controls[place].from), cap) : 0;
    memcpy(out, controls[place < control_count ? place : 0].from, len);
    pthread_mutex_unlock(&lock);
    return len;
}

// --- MIDI ---------------------------------------------------------------------------------

enum { NAMES = 4096 };
static pthread_mutex_t midi_lock = PTHREAD_MUTEX_INITIALIZER; // guards the names
static char midi_names[NAMES];

static atomic_uint midi_round; // counts up as devices come and go

// What the port an event came from is called, asked once for many events in a row.
static const char *sender_of(snd_seq_t *seq, snd_seq_addr_t from) {
    static snd_seq_addr_t last;
    static char name[KEY];
    static unsigned round = UINT32_MAX;
    const unsigned now = atomic_load(&midi_round);
    if (round == now && last.client == from.client && last.port == from.port) return name;
    snd_seq_port_info_t *info;
    snd_seq_port_info_alloca(&info);
    name[0] = 0;
    if (snd_seq_get_any_port_info(seq, from.client, from.port, info) >= 0) snprintf(name, sizeof name, "%s", snd_seq_port_info_get_name(info));
    last = from;
    round = now;
    return name;
}

static void hear_midi(snd_seq_t *seq, const snd_seq_event_t *e) {
    char key[KEY];
    const char *from = sender_of(seq, e->source);
    switch (e->type) {
        case SND_SEQ_EVENT_NOTEON:
        case SND_SEQ_EVENT_NOTEOFF:
            snprintf(key, sizeof key, "midi %u note %u", e->data.note.channel + 1u, e->data.note.note);
            move(key, e->type == SND_SEQ_EVENT_NOTEON ? e->data.note.velocity / 127.0f : 0.0f, from);
            break;
        case SND_SEQ_EVENT_CONTROLLER:
            snprintf(key, sizeof key, "midi %u cc %u", e->data.control.channel + 1u, e->data.control.param);
            move(key, (float)e->data.control.value / 127.0f, from);
            break;
        case SND_SEQ_EVENT_PITCHBEND:
            snprintf(key, sizeof key, "midi %u bend", e->data.control.channel + 1u);
            move(key, (float)(e->data.control.value + 8192) / 16383.0f, from);
            break;
        default: break;
    }
}

// Listens to every input there is and keeps their names. Listening twice to one is refused, which does no harm.
static void list_midi(snd_seq_t *seq, int port) {
    char names[NAMES] = {0};
    size_t used = 0;
    snd_seq_client_info_t *client;
    snd_seq_port_info_t *from;
    snd_seq_client_info_alloca(&client);
    snd_seq_port_info_alloca(&from);
    snd_seq_client_info_set_client(client, -1);
    while (snd_seq_query_next_client(seq, client) >= 0) {
        const int id = snd_seq_client_info_get_client(client);
        if (id == SND_SEQ_CLIENT_SYSTEM || id == snd_seq_client_id(seq)) continue;
        snd_seq_port_info_set_client(from, id);
        snd_seq_port_info_set_port(from, -1);
        while (snd_seq_query_next_port(seq, from) >= 0) {
            const unsigned readable = SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ, can = snd_seq_port_info_get_capability(from);
            // "Midi Through" only repeats what programs send to it.
            if ((can & readable) != readable || can & SND_SEQ_PORT_CAP_NO_EXPORT || strstr(snd_seq_port_info_get_name(from), "Midi Through")) continue;
            snd_seq_connect_from(seq, port, id, snd_seq_port_info_get_port(from));
            const int len = snprintf(names + used, sizeof names - used, "%s%s", used ? "\n" : "", snd_seq_port_info_get_name(from));
            if (len > 0 && used + (size_t)len < sizeof names) used += (size_t)len;
            else names[used] = 0;
        }
    }
    pthread_mutex_lock(&midi_lock);
    memcpy(midi_names, names, sizeof names);
    pthread_mutex_unlock(&midi_lock);
    atomic_fetch_add(&midi_round, 1);
}

typedef struct { snd_seq_t *seq; int port; } Midi;

static void *run_midi(void *context) {
    const Midi m = *(Midi *)context;
    free(context);
    name_thread("livebeat midi");
    list_midi(m.seq, m.port);
    for (;;) {
        snd_seq_event_t *e = NULL;
        const int result = snd_seq_event_input(m.seq, &e);
        if (result == -ENOSPC || result == -EAGAIN || result == -EINTR) continue; // too many at once: the rest goes on
        if (result < 0) return NULL;
        // Something was plugged in or out.
        if (e->type >= SND_SEQ_EVENT_CLIENT_START && e->type <= SND_SEQ_EVENT_PORT_CHANGE) list_midi(m.seq, m.port);
        else hear_midi(m.seq, e);
    }
}

uint64_t viz_midi_start(void) {
    static bool started;
    if (started) return 1;
    Midi *m = calloc(1, sizeof *m);
    pthread_t thread;
    if (!m) return 0;
    int result = snd_seq_open(&m->seq, "default", SND_SEQ_OPEN_INPUT, 0);
    if (result < 0) {
        viz_fail("MIDI is not available: %s", result == -ENOENT ? "the kernel module snd-seq is not loaded" : snd_strerror(result));
        free(m);
        return 0;
    }
    snd_seq_set_client_name(m->seq, "Livebeat");
    result = m->port = snd_seq_create_simple_port(m->seq, "in", SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE, SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    if (result >= 0) result = snd_seq_connect_from(m->seq, m->port, SND_SEQ_CLIENT_SYSTEM, SND_SEQ_PORT_SYSTEM_ANNOUNCE);
    snd_seq_t *seq = m->seq;
    if (result < 0 || pthread_create(&thread, NULL, run_midi, m) != 0) {
        viz_fail("MIDI is not available: %s", snd_strerror(result));
        snd_seq_close(seq);
        free(m);
        return 0;
    }
    pthread_detach(thread);
    return started = true;
}

void viz_midi_hold(void) {} // only the Mac's MIDI needs a helper

// The port a program can send to that has this name.
static bool find_output(snd_seq_t *seq, const char *name, snd_seq_addr_t *found) {
    snd_seq_client_info_t *client;
    snd_seq_port_info_t *to;
    snd_seq_client_info_alloca(&client);
    snd_seq_port_info_alloca(&to);
    snd_seq_client_info_set_client(client, -1);
    while (snd_seq_query_next_client(seq, client) >= 0) {
        const int id = snd_seq_client_info_get_client(client);
        if (id == SND_SEQ_CLIENT_SYSTEM || id == snd_seq_client_id(seq)) continue;
        snd_seq_port_info_set_client(to, id);
        snd_seq_port_info_set_port(to, -1);
        while (snd_seq_query_next_port(seq, to) >= 0) {
            const unsigned writable = SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE;
            if ((snd_seq_port_info_get_capability(to) & writable) != writable || strcmp(snd_seq_port_info_get_name(to), name) != 0) continue;
            *found = (snd_seq_addr_t){.client = (unsigned char)id, .port = (unsigned char)snd_seq_port_info_get_port(to)};
            return true;
        }
    }
    return false;
}

uint64_t viz_midi_send(const uint8_t *device, size_t device_len, uint32_t message) {
    static snd_seq_t *seq; // its own, as the other one belongs to the thread that listens
    static int port;
    static struct { char name[KEY]; snd_seq_addr_t at; } outputs[8];
    static size_t count;
    static unsigned round;
    if (device_len == 0 || device_len >= KEY) return 0;
    char name[KEY];
    memcpy(name, device, device_len);
    name[device_len] = 0;
    if (!seq) {
        if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_OUTPUT, SND_SEQ_NONBLOCK) < 0) {
            seq = NULL;
            return 0;
        }
        snd_seq_set_client_name(seq, "Livebeat lights");
        port = snd_seq_create_simple_port(seq, "out", 0, SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);
    }
    if (port < 0) return 0;
    const unsigned now = atomic_load(&midi_round);
    if (round != now) count = 0;
    round = now;
    size_t at = 0;
    while (at < count && strcmp(outputs[at].name, name) != 0) at++;
    if (at == count) {
        // A device only takes what comes over a connection. One that is there already is refused, which does no harm.
        if (count == COUNT(outputs) || !find_output(seq, name, &outputs[at].at)) return 0;
        snd_seq_connect_to(seq, port, outputs[at].at.client, outputs[at].at.port);
        strcpy(outputs[at].name, name);
        count++;
    }
    const unsigned char channel = message & 0xF, a = message >> 8 & 0x7F, b = message >> 16 & 0x7F;
    snd_seq_event_t e;
    snd_seq_ev_clear(&e);
    switch (message >> 4 & 0xF) {
        case 0x9: snd_seq_ev_set_noteon(&e, channel, a, b); break;
        case 0xB: snd_seq_ev_set_controller(&e, channel, a, b); break;
        case 0xE: snd_seq_ev_set_pitchbend(&e, channel, (b << 7 | a) - 8192); break;
        default: return 0;
    }
    snd_seq_ev_set_source(&e, port);
    snd_seq_ev_set_dest(&e, outputs[at].at.client, outputs[at].at.port);
    snd_seq_ev_set_direct(&e);
    return snd_seq_event_output_direct(seq, &e) >= 0;
}

uint64_t viz_midi_inputs(uint8_t *out, size_t cap) {
    pthread_mutex_lock(&midi_lock);
    const size_t len = give_text(midi_names, out, cap);
    pthread_mutex_unlock(&midi_lock);
    return len;
}

// --- OSC ----------------------------------------------------------------------------------

static void hear_osc(const char *address, float value) {
    if (strncmp(address, "/livebeat/", 10) != 0) {
        char key[KEY];
        if (snprintf(key, sizeof key, "osc %s", address) < KEY) move(key, value, NULL);
        return;
    }
    pthread_mutex_lock(&lock);
    uint32_t i = 0;
    while (i < queued && strcmp(queue[i].address, address) != 0) i++;
    // Only the newest value of a fader matters.
    if (i < QUEUE && strlen(address) < KEY) {
        if (i == queued) queued++;
        strcpy(queue[i].address, address);
        queue[i].value = value;
    }
    pthread_mutex_unlock(&lock);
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

static atomic_int osc_at = -1; // where OSC comes in, and the thread closes the one before

static void *run_osc(void *context) {
    (void)context;
    name_thread("livebeat osc");
    int from = atomic_load(&osc_at);
    static uint8_t packet[65536];
    for (;;) {
        const int now = atomic_load(&osc_at);
        if (now != from) close(from), from = now;
        const ssize_t len = recv(from, packet, sizeof packet, 0); // comes back now and then, see viz_osc_start
        if (len > 0) read_osc(packet, (size_t)len, 0);
        else if (len < 0 && errno == EBADF) return NULL;
    }
}

uint64_t viz_osc_start(uint32_t number) {
    static bool started;
    static uint32_t bound;
    if (started && bound == number) return 1;
    const int at = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    const struct sockaddr_in place = {.sin_family = AF_INET, .sin_port = htons((uint16_t)number), .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (at >= 0) setsockopt(at, SOL_SOCKET, SO_RCVTIMEO, &(struct timeval){.tv_usec = 250000}, sizeof(struct timeval));
    if (at < 0 || number > 65535 || bind(at, (const struct sockaddr *)&place, sizeof place) != 0) {
        viz_fail("could not listen for OSC on port %u: %s", number, number > 65535 ? "there is no such port" : strerror(errno));
        if (at >= 0) close(at);
        return 0;
    }
    atomic_store(&osc_at, at);
    bound = number;
    if (started) return 1;
    pthread_t thread;
    if (pthread_create(&thread, NULL, run_osc, NULL) != 0) {
        viz_fail("could not listen for OSC");
        close(at);
        return 0;
    }
    pthread_detach(thread);
    return started = true;
}

uint64_t viz_osc_take(uint8_t *out, size_t cap, float *value, size_t value_cap) {
    pthread_mutex_lock(&lock);
    size_t len = 0;
    if (queued > 0 && value_cap > 0) {
        queued--;
        len = MIN(strlen(queue[queued].address), cap);
        memcpy(out, queue[queued].address, len);
        value[0] = queue[queued].value;
    }
    pthread_mutex_unlock(&lock);
    return len;
}
