// Reads audio files with FFmpeg, and plays through whatever output PipeWire uses now. For ../sound.c.
#include "../sound.h"
#include "linux.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswresample/swresample.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <stdio.h>
#include <sys/stat.h>

struct Song {
    AVFormatContext *in;
    AVCodecContext *codec;
    SwrContext *convert;
    AVPacket *packet;
    AVFrame *frame;
    int stream;
    bool drained; // nothing more comes out of the file
    float *left_over; // samples decoded that nobody took yet
    size_t have, at, room; // in frames
    double skip_to; // a seek lands on a packet before the second wanted; less than 0 when it is there
};

void song_close(Song *s) {
    av_packet_free(&s->packet);
    av_frame_free(&s->frame);
    swr_free(&s->convert);
    avcodec_free_context(&s->codec);
    avformat_close_input(&s->in);
    free(s->left_over);
    free(s);
}

Song *song_open(const uint8_t *path, size_t len, SongShape *shape) {
    char *file = whole_path(path, len);
    struct stat is;
    if (!file) return NULL;
    if (stat(file, &is) != 0 || S_ISDIR(is.st_mode)) {
        viz_fail("there is no audio file at %.*s", (int)len, (const char *)path);
        free(file);
        return NULL;
    }
    Song *s = calloc(1, sizeof *s);
    int result = s ? avformat_open_input(&s->in, file, NULL, NULL) : AVERROR(ENOMEM);
    if (result >= 0) result = avformat_find_stream_info(s->in, NULL);
    const AVCodec *codec = NULL;
    if (result >= 0) result = s->stream = av_find_best_stream(s->in, AVMEDIA_TYPE_AUDIO, -1, -1, &codec, 0);
    if (result >= 0) {
        for (unsigned i = 0; i < s->in->nb_streams; i++) if ((int)i != s->stream) s->in->streams[i]->discard = AVDISCARD_ALL;
        s->codec = avcodec_alloc_context3(codec);
        s->packet = av_packet_alloc();
        s->frame = av_frame_alloc();
        result = s->codec && s->packet && s->frame ? avcodec_parameters_to_context(s->codec, s->in->streams[s->stream]->codecpar) : AVERROR(ENOMEM);
        if (result >= 0) s->codec->pkt_timebase = s->in->streams[s->stream]->time_base;
        if (result >= 0) result = avcodec_open2(s->codec, codec, NULL);
    }
    if (result >= 0) {
        const AVCodecContext *c = s->codec;
        if (c->ch_layout.nb_channels < 1 || c->ch_layout.nb_channels > MOST_CHANNELS || c->sample_rate <= 0) result = AVERROR_INVALIDDATA;
        else result = swr_alloc_set_opts2(&s->convert, &c->ch_layout, AV_SAMPLE_FMT_FLT, c->sample_rate, &c->ch_layout, c->sample_fmt, c->sample_rate, 0, NULL);
        if (result >= 0) result = swr_init(s->convert);
    }
    if (result >= 0) {
        const AVStream *from = s->in->streams[s->stream];
        const double seconds = from->duration > 0 && from->duration != AV_NOPTS_VALUE ? (double)from->duration * av_q2d(from->time_base)
                             : s->in->duration > 0 && s->in->duration != AV_NOPTS_VALUE ? (double)s->in->duration / AV_TIME_BASE : 0.0;
        *shape = (SongShape){.rate = s->codec->sample_rate, .seconds = seconds, .channels = (uint32_t)s->codec->ch_layout.nb_channels};
        s->skip_to = -1.0;
        if (!(seconds > 0.0)) result = AVERROR_INVALIDDATA;
    }
    if (result < 0) {
        char why[AV_ERROR_MAX_STRING_SIZE] = {0};
        av_strerror(result, why, sizeof why);
        if (result == AVERROR_STREAM_NOT_FOUND) viz_fail("%s has no sound", file_name(file));
        else viz_fail("could not play %s: %s", file_name(file), why);
        if (s) song_close(s);
        s = NULL;
    }
    free(file);
    return s;
}

// Decodes on until there are samples left over. False at the end.
static bool decode_more(Song *s) {
    const size_t channels = (size_t)s->codec->ch_layout.nb_channels;
    while (true) {
        const int result = avcodec_receive_frame(s->codec, s->frame);
        if (result >= 0) {
            const int count = s->frame->nb_samples;
            if ((size_t)count > s->room) {
                float *more = realloc(s->left_over, (size_t)count * channels * sizeof *more);
                if (!more) return false;
                s->left_over = more;
                s->room = (size_t)count;
            }
            uint8_t *into = (uint8_t *)s->left_over;
            const int got = swr_convert(s->convert, &into, count, (const uint8_t *const *)s->frame->extended_data, count);
            s->at = 0;
            s->have = got > 0 ? (size_t)got : 0;
            if (s->skip_to >= 0.0 && s->frame->best_effort_timestamp != AV_NOPTS_VALUE) {
                const AVStream *from = s->in->streams[s->stream];
                const int64_t start = from->start_time == AV_NOPTS_VALUE ? 0 : from->start_time;
                const double begins = (double)(s->frame->best_effort_timestamp - start) * av_q2d(from->time_base), early = (s->skip_to - begins) * s->codec->sample_rate;
                if (early >= (double)s->have) s->have = 0;
                else {
                    if (early > 0.0) s->at = (size_t)early;
                    s->skip_to = -1.0;
                }
            }
            av_frame_unref(s->frame);
            if (s->have > s->at) return true;
            continue;
        }
        if (result != AVERROR(EAGAIN) || s->drained) return false;
        const int read = av_read_frame(s->in, s->packet);
        if (read < 0) {
            s->drained = true;
            avcodec_send_packet(s->codec, NULL);
            continue;
        }
        // A packet that is broken is left out, the rest still plays.
        if (s->packet->stream_index == s->stream) avcodec_send_packet(s->codec, s->packet);
        av_packet_unref(s->packet);
    }
}

size_t song_read(Song *s, float *samples, size_t frames) {
    const size_t channels = (size_t)s->codec->ch_layout.nb_channels;
    size_t done = 0;
    while (done < frames) {
        if (s->at == s->have && !decode_more(s)) break;
        const size_t count = MIN(frames - done, s->have - s->at);
        memcpy(samples + done * channels, s->left_over + s->at * channels, count * channels * sizeof *samples);
        s->at += count;
        done += count;
    }
    return done;
}

bool song_seek(Song *s, double second) {
    const AVStream *from = s->in->streams[s->stream];
    const int64_t start = from->start_time == AV_NOPTS_VALUE ? 0 : from->start_time;
    if (av_seek_frame(s->in, s->stream, start + (int64_t)(second / av_q2d(from->time_base)), AVSEEK_FLAG_BACKWARD) < 0) return false;
    avcodec_flush_buffers(s->codec);
    s->drained = false;
    s->have = s->at = 0;
    s->skip_to = second;
    return true;
}

// --- The speakers -------------------------------------------------------------------------

typedef struct {
    End end; // first, as `connect` gets this
    uint32_t rate;
    char target[24]; // empty: whatever output is in use
} Speaker;
static Speaker *speaker; // the window's thread changes it
static char speaker_name[256];
static _Atomic double delay = -1.0;

static void on_wanted(void *context) {
    Speaker *s = context;
    struct pw_buffer *b = pw_stream_dequeue_buffer(s->end.stream);
    if (!b) return;
    struct spa_data *d = &b->buffer->datas[0];
    if (d->data) {
        uint32_t frames = d->maxsize / (2 * (uint32_t)sizeof(float));
        if (b->requested > 0) frames = (uint32_t)MIN(b->requested, frames);
        speaker_fill(d->data, frames);
        *d->chunk = (struct spa_chunk){.size = frames * 2 * (uint32_t)sizeof(float), .stride = 2 * (int32_t)sizeof(float)};
        struct pw_time now;
        if (pw_stream_get_time_n(s->end.stream, &now, sizeof now) >= 0 && now.rate.denom > 0) {
            atomic_store(&delay, (double)now.delay * now.rate.num / now.rate.denom + (double)(now.buffered + now.queued / (2 * sizeof(float)) + frames) / s->rate);
        }
    }
    pw_stream_queue_buffer(s->end.stream, b);
}

static const struct pw_stream_events stream_events = {PW_VERSION_STREAM_EVENTS, .process = on_wanted};

static void connect_speaker(End *end) {
    Speaker *s = (Speaker *)end;
    struct pw_properties *about = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback", PW_KEY_MEDIA_ROLE, "Music",
        PW_KEY_APP_NAME, "Livebeat", PW_KEY_NODE_NAME, "Livebeat song", NULL);
    if (s->target[0]) {
        pw_properties_set(about, PW_KEY_TARGET_OBJECT, s->target);
        // When it is unplugged, silence is better than an output nobody chose.
        pw_properties_set(about, "node.dont-fallback", "true");
        pw_properties_set(about, "node.linger", "true");
    }
    if (!(end->stream = pw_stream_new(pipe_core(), "Livebeat song", about))) return;
    pw_stream_add_listener(end->stream, (struct spa_hook *)end->hook, &stream_events, s);
    uint8_t room[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(room, sizeof room);
    const struct spa_pod *wanted = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat,
        &SPA_AUDIO_INFO_RAW_INIT(.format = SPA_AUDIO_FORMAT_F32, .rate = s->rate, .channels = 2, .position = {SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR}));
    pw_stream_connect(end->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY, PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS, &wanted, 1);
}

bool speaker_loops(const char *name) {
    Found found = {0};
    if (*name && !pipe_find(1 << A_SINK, name, "", false, &found)) return false;
    // Which one the system uses can change at any time, so that one is out of the question altogether.
    if (!heard_is(*name ? found.target : NULL)) return false;
    viz_fail("Livebeat would hear itself, as its input is what this PC plays; pick another input or output");
    return true;
}

bool speaker_lost(void) {
    Found found = {0};
    return speaker && speaker->target[0] && (!pipe_find(1 << A_SINK, speaker_name, "", false, &found) || strcmp(found.target, speaker->target) != 0);
}

bool speaker_open(double rate, const char *name) {
    if (!pipe_open()) return false;
    Found found = {0};
    if (*name && !pipe_find(1 << A_SINK, name, "", false, &found)) {
        viz_fail("there is no output called \"%s\" now", name);
        return false;
    }
    Speaker *s = calloc(1, sizeof *s);
    if (!s) {
        viz_fail("out of memory");
        return false;
    }
    s->end.connect = connect_speaker;
    s->rate = (uint32_t)rate;
    if (*name) memcpy(s->target, found.target, sizeof s->target);
    snprintf(speaker_name, sizeof speaker_name, "%s", name);
    pipe_add(&s->end);
    speaker = s;
    return true;
}

void speaker_close(void) {
    if (!speaker) return;
    pipe_remove(&speaker->end);
    free(speaker);
    speaker = NULL;
    atomic_store(&delay, -1.0);
}

double speaker_delay(void) { return atomic_load(&delay); }
