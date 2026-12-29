// A PipeWire receiver that measures what another program such as OBS actually gets. The twin of ../mac/probe.m.
#include "linux.h"

#include <pipewire/pipewire.h>
#include <spa/param/video/format-utils.h>
#include <stdio.h>
#include <time.h>

typedef struct {
    End end; // first, as `connect` gets this
    char target[24];
    struct spa_video_info_raw sent;
    uint64_t frames;
    double first, last, longest;
    uint8_t *pixels; // of the last frame, tightly packed
    uint32_t width, height;
} Probe;

static void on_param(void *context, uint32_t id, const struct spa_pod *param) {
    Probe *p = context;
    if (id != SPA_PARAM_Format || !param || spa_format_video_raw_parse(param, &p->sent) < 0) return;
    free(p->pixels);
    p->width = p->sent.size.width;
    p->height = p->sent.size.height;
    p->pixels = calloc((size_t)p->width * p->height, 4);
}

static void on_picture(void *context) {
    Probe *p = context;
    for (struct pw_buffer *b; (b = pw_stream_dequeue_buffer(p->end.stream)); pw_stream_queue_buffer(p->end.stream, b)) {
        const struct spa_data *d = &b->buffer->datas[0];
        const size_t row = (size_t)p->width * 4, stride = d->chunk->stride > 0 ? (size_t)d->chunk->stride : row;
        if (!d->data || !p->pixels || d->chunk->offset + stride * (p->height - 1) + row > d->maxsize) continue;
        const double now = seconds_now();
        if (p->frames++ == 0) p->first = now;
        else p->longest = MAX(p->longest, now - p->last);
        p->last = now;
        for (uint32_t y = 0; y < p->height; y++) memcpy(p->pixels + y * row, (const uint8_t *)d->data + d->chunk->offset + y * stride, row);
    }
}

static const struct pw_stream_events stream_events = {PW_VERSION_STREAM_EVENTS, .param_changed = on_param, .process = on_picture};

static void connect_probe(End *end) {
    Probe *p = (Probe *)end;
    if (!(end->stream = pw_stream_new(pipe_core(), "Livebeat probe", pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_TARGET_OBJECT, p->target, NULL)))) return;
    pw_stream_add_listener(end->stream, (struct spa_hook *)end->hook, &stream_events, p);
    uint8_t room[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(room, sizeof room);
    const struct spa_pod *wanted = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat,
        SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
        SPA_FORMAT_VIDEO_format, SPA_POD_CHOICE_ENUM_Id(3, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRA));
    pw_stream_connect(end->stream, PW_DIRECTION_INPUT, PW_ID_ANY, PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, &wanted, 1);
}

static void sleep_for(double seconds) { nanosleep(&(struct timespec){(time_t)seconds, (long)((seconds - (double)(time_t)seconds) * 1e9)}, NULL); }

uint64_t viz_probe(const uint8_t *name, size_t name_len, double seconds, const uint8_t *png, size_t png_len, double *out, size_t out_len) {
    char wanted[256];
    if (out_len < 5 || name_len >= sizeof wanted) {
        viz_fail(out_len < 5 ? "viz_probe needs five results" : "the PipeWire name is too long");
        return 0;
    }
    memcpy(wanted, name, name_len);
    wanted[name_len] = 0;
    if (!pipe_open()) return 0;
    Found found;
    bool there = false;
    for (int i = 0; i < 30 && !(there = pipe_find(1u << AN_APP, wanted, "", false, &found)); i++) sleep_for(0.1);
    if (!there) {
        viz_fail("no PipeWire video source named \"%s\"", wanted);
        return 0;
    }
    Probe p = {.end.connect = connect_probe};
    memcpy(p.target, found.target, sizeof p.target);
    pipe_add(&p.end);
    sleep_for(seconds);
    pipe_remove(&p.end);
    out[0] = (double)p.frames;
    out[1] = p.frames > 1 ? (double)(p.frames - 1) / (p.last - p.first) : 0.0;
    out[2] = p.longest * 1000.0;
    out[3] = p.width;
    out[4] = p.height;
    char *file = whole_path(png, png_len);
    const bool wrote = file && p.frames > 0 && write_picture(p.pixels, p.width * 4, p.width, p.height, file, 0);
    if (!wrote) viz_fail(p.frames ? "could not write %.*s" : "the source sent no frame for %.*s", (int)png_len, (const char *)png);
    free(file);
    free(p.pixels);
    return wrote;
}
