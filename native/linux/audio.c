// Live input: one PipeWire node mixed down to mono for ../sound.c. Besides microphones and line inputs, PipeWire
// can listen to what an output plays, so no virtual cable is needed. The twin of ../mac/audio.m and ../win/audio.c.
#include "../sound.h"
#include "linux.h"

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <stdio.h>

enum { NAME = 512 };
// Whatever the PC plays right now, also when the user changes over to headphones. The first one in the list, and
// the start of `Settings.input` in settings.blood.
static const char ALL_IT_PLAYS[] = "What this PC plays";
static const char AN_OUTPUT[] = " (what it plays)";
enum { INPUTS = 1 << A_SOURCE | 1 << A_SINK };


typedef struct {
    End end; // first, as `connect` gets this
    char target[24]; // empty: whatever output is in use
    bool is_output;
    atomic_uint channels;
} Listening;
static Listening *listening; // main thread only

uint64_t viz_audio_inputs(uint8_t *out, size_t cap) {
    if (!pipe_open()) return 0;
    char *names = pipe_names(INPUTS, AN_OUTPUT, "\n"), *all = NULL;
    if (asprintf(&all, "%s%s%s", ALL_IT_PLAYS, names && *names ? "\n" : "", names ? names : "") < 0) all = NULL;
    const size_t len = give_text(all, out, cap);
    free(names);
    free(all);
    return MIN(len, cap);
}

uint64_t viz_audio_outputs(uint8_t *out, size_t cap) {
    if (!pipe_open()) return 0;
    char *names = pipe_names(1 << A_SINK, "", "\n");
    const size_t len = names ? give_text(names, out, cap) : 0;
    free(names);
    return MIN(len, cap);
}

bool heard_is(const char *target) {
    return listening && listening->is_output && (!listening->target[0] || !target || strcmp(target, listening->target) == 0);
}

static void on_format(void *context, uint32_t id, const struct spa_pod *param) {
    Listening *l = context;
    struct spa_audio_info_raw is = {0};
    if (id != SPA_PARAM_Format || !param || spa_format_audio_raw_parse(param, &is) < 0) return;
    atomic_store(&l->channels, is.channels);
    if (is.rate > 0) heard_rate((float)is.rate);
}

static void on_sound(void *context) {
    Listening *l = context;
    struct pw_buffer *b = pw_stream_dequeue_buffer(l->end.stream);
    if (!b) return;
    const struct spa_data *d = &b->buffer->datas[0];
    const uint32_t channels = atomic_load(&l->channels);
    if (d->data && channels > 0) {
        const uint32_t from = MIN(d->chunk->offset, d->maxsize), frames = MIN(d->chunk->size, d->maxsize - from) / (channels * (uint32_t)sizeof(float));
        heard_put((const float *)((const uint8_t *)d->data + from), channels, frames);
    }
    pw_stream_queue_buffer(l->end.stream, b);
}

static const struct pw_stream_events stream_events = {PW_VERSION_STREAM_EVENTS, .param_changed = on_format, .process = on_sound};

static void connect_input(End *end) {
    Listening *l = (Listening *)end;
    struct pw_properties *about = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Music",
        PW_KEY_APP_NAME, "Livebeat", PW_KEY_NODE_NAME, "Livebeat input", PW_KEY_NODE_LATENCY, "512/48000", NULL);
    if (l->is_output) pw_properties_set(about, PW_KEY_STREAM_CAPTURE_SINK, "true");
    if (l->target[0]) {
        pw_properties_set(about, PW_KEY_TARGET_OBJECT, l->target);
        // When it is unplugged, silence is better than a microphone nobody chose.
        pw_properties_set(about, "node.dont-fallback", "true");
        pw_properties_set(about, "node.linger", "true");
    }
    if (!(end->stream = pw_stream_new(pipe_core(), "Livebeat input", about))) return;
    pw_stream_add_listener(end->stream, (struct spa_hook *)end->hook, &stream_events, l);
    uint8_t room[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(room, sizeof room);
    // As many channels and as fast as it runs anyway.
    const struct spa_pod *wanted = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &SPA_AUDIO_INFO_RAW_INIT(.format = SPA_AUDIO_FORMAT_F32));
    pw_stream_connect(end->stream, PW_DIRECTION_INPUT, PW_ID_ANY, PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS, &wanted, 1);
}

uint64_t viz_audio_start(const uint8_t *name, size_t name_len) {
    char wanted[NAME];
    if (name_len >= sizeof wanted) {
        viz_fail("the input's name is too long");
        return 0;
    }
    memcpy(wanted, name, name_len);
    wanted[name_len] = 0;
    if (!pipe_open()) return 0;
    Found found = {.kind = A_SINK};
    const bool everything = strcmp(wanted, ALL_IT_PLAYS) == 0;
    if (!everything && !pipe_find(INPUTS, wanted, AN_OUTPUT, true, &found)) {
        char *names = pipe_names(INPUTS, AN_OUTPUT, ", ");
        viz_fail("no input device matches \"%s\"; found: %s, %s", wanted, ALL_IT_PLAYS, names ? names : "");
        free(names);
        return 0;
    }
    Listening *l = calloc(1, sizeof *l);
    if (!l) {
        viz_fail("out of memory");
        return 0;
    }
    l->end.connect = connect_input;
    l->is_output = found.kind == A_SINK;
    if (!everything) memcpy(l->target, found.target, sizeof l->target);
    viz_audio_stop(); // two devices must never write the ring at once
    pipe_add(&l->end);
    listening = l;
    return 1;
}

void viz_audio_stop(void) {
    if (!listening) return;
    pipe_remove(&listening->end);
    free(listening);
    listening = NULL;
}
