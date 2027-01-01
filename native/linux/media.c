// Pictures from elsewhere: folders of images, videos through FFmpeg, and cameras and other apps through PipeWire. The
// twin of ../mac/media.m and ../win/media.c.
#include "linux.h"
#include "../ndi.h"

#include <dirent.h>
#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <math.h>
#include <pipewire/pipewire.h>
#include <spa/param/format-utils.h>
#include <spa/param/video/format-utils.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "frames.h"

enum { QUEUED_FRAMES = 8, SPARES = 4, LARGEST_FOLDER_IMAGE = 2560, LOADED = 8, MOST_DECODERS = 8 };
static const uint64_t LIVE = UINT64_MAX; // less its kind, who owns a live input: all nodes that show it
static const VkFormat VIDEO_FORMAT = VK_FORMAT_B8G8R8A8_SRGB, FINE_FORMAT = VK_FORMAT_R16G16B16A16_SFLOAT;

typedef struct { Picture *picture; double place; } Decoded; // on a line that runs on through every repeat
typedef struct { enum { EMPTY, LOADING, READY } state; uint64_t index; Picture *picture; } Loaded;

// What PipeWire sent last, as it came.
typedef struct {
    uint8_t *data;
    size_t size, room;
    size_t at[4]; // where each part starts
    int stride[4], parts;
    int width, height;
    enum AVPixelFormat format; // none for JPEG
    enum AVColorRange range;
    bool fresh;
} Letter;

typedef struct {
    End end; // first, as `connect` gets this. The live input's own end of PipeWire
    atomic_int held; // by the table, and by every thread that works on it
    uint64_t owner;
    char *path;
    pthread_mutex_t lock;
    pthread_cond_t changed;
    Picture *shown;
    float aspect;
    double duration;
    int quarter; // how often it has to be turned to the right
    bool closed;
    // Video
    bool is_video;
    Decoded queue[QUEUED_FRAMES];
    uint32_t queued;
    Picture *spare[SPARES]; // to decode the next ones into
    double start, shown_place;
    bool jump, landed, broken; // `landed`: a picture came since the last jump
    // Folder
    char **files;
    uint64_t count;
    Loaded loaded[LOADED];
    // Camera, app or NDI source, by the name the user picked. Tended on the main thread.
    char *wanted;
    uint32_t kind; // VIZ_LIVE_...
    bool running; // it is connected
    char target[24]; // to this one
    double since; // it was connected
    char problem[256];
    uint32_t run; // counts the connections, so a thread knows when it is no longer wanted
    struct spa_video_info sent; // PipeWire's thread only
    Letter letter;
    NdiInput *ndi;
    uint8_t *pixels; // of the last NDI picture, on NDI's thread only
    size_t room;
} Media;

static Media *media[VIZ_MEDIA];
static pthread_mutex_t media_lock = PTHREAD_MUTEX_INITIALIZER; // guards the table, not what is in it

static Media *media_new(uint64_t owner, char *path) {
    Media *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    atomic_init(&m->held, 1);
    m->owner = owner;
    m->path = path;
    m->aspect = 1.0f;
    pthread_mutex_init(&m->lock, NULL);
    pthread_cond_init(&m->changed, NULL);
    return m;
}

static Media *media_hold(Media *m) {
    if (m) atomic_fetch_add(&m->held, 1);
    return m;
}

static void media_drop(Media *m) {
    if (!m || atomic_fetch_sub(&m->held, 1) > 1) return;
    picture_drop(m->shown);
    for (uint32_t i = 0; i < m->queued; i++) picture_drop(m->queue[i].picture);
    for (int i = 0; i < SPARES; i++) picture_drop(m->spare[i]);
    for (int i = 0; i < LOADED; i++) picture_drop(m->loaded[i].picture);
    for (uint64_t i = 0; i < m->count; i++) free(m->files[i]);
    free(m->files);
    free(m->letter.data);
    free(m->pixels);
    free(m->wanted);
    free(m->path);
    pthread_mutex_destroy(&m->lock);
    pthread_cond_destroy(&m->changed);
    free(m);
}

// Held for the caller.
static Media *media_at(uint64_t slot) {
    if (slot < VIZ_IMAGES || slot >= VIZ_IMAGES + VIZ_MEDIA) return NULL;
    pthread_mutex_lock(&media_lock);
    Media *m = media_hold(media[slot - VIZ_IMAGES]);
    pthread_mutex_unlock(&media_lock);
    return m;
}

// The slot for a new medium, or that of the same one opened before.
static uint64_t place_for(uint64_t owner, const char *path, bool *known) {
    uint64_t slot = UINT64_MAX;
    *known = false;
    pthread_mutex_lock(&media_lock);
    for (int i = VIZ_MEDIA - 1; i >= 0; i--) {
        if (media[i] && media[i]->owner == owner && strcmp(media[i]->path, path) == 0) {
            *known = true;
            slot = (uint64_t)i + VIZ_IMAGES;
            break;
        }
        if (!media[i]) slot = (uint64_t)i + VIZ_IMAGES;
    }
    pthread_mutex_unlock(&media_lock);
    if (slot == UINT64_MAX) viz_fail("%d videos, folders and live inputs are open already; remove one first", VIZ_MEDIA);
    return slot;
}

static uint64_t give(uint64_t slot, Media *m) {
    pthread_mutex_lock(&media_lock);
    Media *before = media[slot - VIZ_IMAGES];
    media[slot - VIZ_IMAGES] = m;
    pthread_mutex_unlock(&media_lock);
    media_drop(before);
    return slot;
}

static void no_place(void) { viz_fail("out of memory"); }

// Until the wanted picture is there, wait for it: only previews do, as the show must go on.
static void wait_for_change(Media *m) {
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += 2;
    pthread_cond_timedwait(&m->changed, &m->lock, &until);
}

// --- Threads --------------------------------------------------------------------------------

// Their pictures live on the card, so it can only close once they are all done.
static pthread_mutex_t threads_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t threads_done = PTHREAD_COND_INITIALIZER;
static int threads;

typedef struct { void (*work)(void *); void *context; } Job;

static void *run_job(void *given) {
    const Job job = *(Job *)given;
    free(given);
    job.work(job.context);
    pthread_mutex_lock(&threads_lock);
    if (--threads == 0) pthread_cond_broadcast(&threads_done);
    pthread_mutex_unlock(&threads_lock);
    return NULL;
}

static bool start(void (*work)(void *), void *context) {
    Job *job = malloc(sizeof *job);
    pthread_t thread;
    if (!job) return false;
    *job = (Job){work, context};
    pthread_mutex_lock(&threads_lock);
    const bool ok = pthread_create(&thread, NULL, run_job, job) == 0;
    if (ok) threads++;
    pthread_mutex_unlock(&threads_lock);
    if (ok) pthread_detach(thread);
    else free(job);
    return ok;
}

void media_wait(void) {
    pthread_mutex_lock(&threads_lock);
    while (threads > 0) pthread_cond_wait(&threads_done, &threads_lock);
    pthread_mutex_unlock(&threads_lock);
}

// --- Pictures -------------------------------------------------------------------------------

// These pixels as a picture: a spare one that no frame shows any more, or a new one.
static Picture *to_picture(Media *m, VkFormat format, uint32_t width, uint32_t height, const void *pixels, size_t stride) {
    Picture *p = NULL;
    pthread_mutex_lock(&m->lock);
    for (int i = 0; i < SPARES && !p; i++) {
        Picture *one = m->spare[i];
        if (!one) continue;
        const bool fits = one->width == width && one->height == height && one->format == format;
        if (fits && atomic_load(&one->held) > 1) continue; // still on its way through the card
        if (fits) p = one;
        else picture_drop(one);
        m->spare[i] = NULL;
    }
    pthread_mutex_unlock(&m->lock);
    if (!p) return picture_make(format, width, height, FOR_SHADERS, pixels, stride);
    if (picture_fill(p, pixels, stride)) return p;
    picture_drop(p);
    return NULL;
}

// With the lock held.
static void give_back(Media *m, Picture *p) {
    if (!p) return;
    for (int i = 0; i < SPARES; i++) {
        if (m->spare[i]) continue;
        m->spare[i] = p;
        return;
    }
    picture_drop(p);
}

static Picture *frame_picture(Media *m, SwsContext **with, AVFrame *f) {
    const bool clear = has_alpha(f);
    AVFrame *plain = to_bgra(with, f, f->width, f->height);
    if (!plain) return NULL;
    const uint32_t w = (uint32_t)plain->width, h = (uint32_t)plain->height;
    Picture *made = NULL;
    if (!clear) made = to_picture(m, VIDEO_FORMAT, w, h, plain->data[0], (size_t)plain->linesize[0]);
    else {
        // What is half see-through has to be multiplied in linear light, which 8 bits cannot hold.
        uint16_t *linear = malloc((size_t)w * h * 8);
        for (uint32_t y = 0; linear && y < h; y++) to_linear(plain->data[0] + (ptrdiff_t)y * plain->linesize[0], linear + (size_t)y * w * 4, w);
        if (linear) made = to_picture(m, FINE_FORMAT, w, h, linear, (size_t)w * 8);
        free(linear);
    }
    av_frame_free(&plain);
    return made;
}

// --- Videos -------------------------------------------------------------------------------

typedef struct {
    Media *m;
    AVFormatContext *in;
    AVCodecContext *codec;
    int stream;
    SwsContext *with;
    double origin; // when the first picture comes, which many files put a little after 0
} Decoder;

static void decoder_free(Decoder *d) {
    if (!d) return;
    avcodec_free_context(&d->codec);
    avformat_close_input(&d->in);
    sws_free_context(&d->with);
    free(d);
}

// Reads the video from `from` to its end into the queue. Returns when it ends, when another
// place is wanted, or when the video goes away. `repeat` is how often it played through before.
static void read_through(Decoder *d, double repeat, double from, AVPacket *packet, AVFrame *frame) {
    Media *m = d->m;
    const AVStream *s = d->in->streams[d->stream];
    const double tick = av_q2d(s->time_base);
    const AVRational rate = av_guess_frame_rate(d->in, (AVStream *)s, NULL);
    const double usual = rate.num > 0 && rate.den > 0 ? av_q2d(av_inv_q(rate)) : 1.0 / 30.0;
    const int64_t first = s->start_time != AV_NOPTS_VALUE ? s->start_time : 0;
    const int64_t to = from > 0.0 ? (int64_t)floor((d->origin + from) / tick) : first;
    // Decoding starts at a whole picture before the place.
    if (av_seek_frame(d->in, d->stream, to, AVSEEK_FLAG_BACKWARD) < 0) av_seek_frame(d->in, d->stream, first, AVSEEK_FLAG_BACKWARD | AVSEEK_FLAG_ANY);
    avcodec_flush_buffers(d->codec);
    uint32_t frames = 0;
    double last = from - usual;
    bool ended = false;
    while (true) {
        const int got = avcodec_receive_frame(d->codec, frame);
        if (got == AVERROR(EAGAIN) && !ended) {
            const int read = av_read_frame(d->in, packet);
            if (read < 0) {
                ended = true;
                avcodec_send_packet(d->codec, NULL);
            } else if (packet->stream_index == d->stream) avcodec_send_packet(d->codec, packet); // a broken one is skipped
            av_packet_unref(packet);
            pthread_mutex_lock(&m->lock);
            const bool stop = m->closed || m->jump;
            pthread_mutex_unlock(&m->lock);
            if (stop) return;
            continue;
        }
        if (got < 0) break;
        double at = frame->best_effort_timestamp != AV_NOPTS_VALUE ? (double)frame->best_effort_timestamp * tick : NAN;
        if (from == 0.0 && frames == 0 && !isnan(at)) d->origin = at;
        at = isnan(at) ? last + usual : at - d->origin;
        last = at;
        const double lasts = frame->duration > 0 ? (double)frame->duration * tick : usual;
        // Those up to the place are not shown.
        const bool early = from > 0.0 && at + lasts <= from + 1e-4;
        Decoded next = {.place = repeat * m->duration + MAX(at, 0.0)};
        if (!early) next.picture = frame_picture(m, &d->with, frame);
        av_frame_unref(frame);
        pthread_mutex_lock(&m->lock);
        while (next.picture && m->queued >= QUEUED_FRAMES && !m->closed && !m->jump) pthread_cond_wait(&m->changed, &m->lock);
        const bool stop = m->closed || m->jump;
        if (next.picture && !stop) {
            m->queue[m->queued++] = next;
            m->landed = true;
            frames++;
            pthread_cond_broadcast(&m->changed);
        } else give_back(m, next.picture);
        pthread_mutex_unlock(&m->lock);
        if (stop) return;
    }
    // Nothing at all from the start means it never will.
    if (frames == 0 && from == 0.0) {
        pthread_mutex_lock(&m->lock);
        m->broken = true;
        pthread_cond_broadcast(&m->changed);
        while (!m->closed) pthread_cond_wait(&m->changed, &m->lock);
        pthread_mutex_unlock(&m->lock);
    }
}

static void decode(void *context) {
    Decoder *d = context;
    Media *m = d->m;
    name_thread("livebeat video");
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    pthread_mutex_lock(&m->lock);
    while (!m->closed && packet && frame) {
        const double repeat = floor(m->start / m->duration), from = m->start - repeat * m->duration;
        m->jump = false;
        pthread_mutex_unlock(&m->lock);
        read_through(d, repeat, from, packet, frame);
        pthread_mutex_lock(&m->lock);
        // On to the next repeat without a gap, unless somewhere else was asked for.
        if (!m->jump) m->start = (repeat + 1.0) * m->duration;
    }
    pthread_mutex_unlock(&m->lock);
    av_packet_free(&packet);
    av_frame_free(&frame);
    decoder_free(d);
    media_drop(m);
}

// Opens the file and its decoder, or says why not.
static Decoder *open_video(const char *file, double *duration) {
    const char *name = file_name(file);
    Decoder *d = calloc(1, sizeof *d);
    if (!d) {
        no_place();
        return NULL;
    }
    int result = avformat_open_input(&d->in, file, NULL, NULL);
    if (result >= 0) result = avformat_find_stream_info(d->in, NULL);
    const AVCodec *codec = NULL;
    if (result >= 0) result = d->stream = av_find_best_stream(d->in, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (result == AVERROR_STREAM_NOT_FOUND) viz_fail("%s has no picture", name);
    else if (result == AVERROR_DECODER_NOT_FOUND) viz_fail("Livebeat has no decoder for the video in %s; save it as H.264", name);
    else if (result >= 0) {
        const AVStream *s = d->in->streams[d->stream];
        for (unsigned i = 0; i < d->in->nb_streams; i++) if ((int)i != d->stream) d->in->streams[i]->discard = AVDISCARD_ALL; // the sound is not for us to play
        d->codec = avcodec_alloc_context3(codec);
        result = d->codec ? avcodec_parameters_to_context(d->codec, s->codecpar) : AVERROR(ENOMEM);
        if (d->codec) {
            d->codec->pkt_timebase = s->time_base;
            d->codec->thread_count = (int)MIN(MAX(sysconf(_SC_NPROCESSORS_ONLN), 1), MOST_DECODERS);
        }
        if (result >= 0) result = avcodec_open2(d->codec, codec, NULL);
        *duration = s->duration > 0 && s->duration != AV_NOPTS_VALUE ? (double)s->duration * av_q2d(s->time_base)
                  : d->in->duration > 0 && d->in->duration != AV_NOPTS_VALUE ? (double)d->in->duration / AV_TIME_BASE : 0.0;
        if (result >= 0 && !(*duration > 0.0)) {
            viz_fail("%s does not say how long it is; save it again as MP4", name);
            decoder_free(d);
            return NULL;
        }
    }
    if (result >= 0) return d;
    char why[AV_ERROR_MAX_STRING_SIZE] = {0};
    av_strerror(result, why, sizeof why);
    if (result != AVERROR_STREAM_NOT_FOUND && result != AVERROR_DECODER_NOT_FOUND) viz_fail("could not play the video in %s: %s", name, why);
    decoder_free(d);
    return NULL;
}

uint64_t viz_video_open(uint64_t owner, const uint8_t *path, size_t path_len) {
    if (path_len == 0) {
        viz_fail("no video chosen");
        return UINT64_MAX;
    }
    char *file = whole_path(path, path_len);
    struct stat is;
    if (!file) return UINT64_MAX;
    if (stat(file, &is) != 0 || S_ISDIR(is.st_mode)) {
        viz_fail("there is no video at %.*s", (int)path_len, (const char *)path);
        free(file);
        return UINT64_MAX;
    }
    bool known;
    const uint64_t slot = place_for(owner, file, &known);
    if (known || slot == UINT64_MAX) {
        free(file);
        return slot;
    }
    double duration = 0.0;
    Decoder *d = gpu.device ? open_video(file, &duration) : NULL;
    Media *m = d ? media_new(owner, file) : NULL;
    if (!m) {
        if (d) no_place();
        decoder_free(d);
        free(file);
        return UINT64_MAX;
    }
    const AVStream *s = d->in->streams[d->stream];
    const AVPacketSideData *turned = av_packet_side_data_get(s->codecpar->coded_side_data, s->codecpar->nb_coded_side_data, AV_PKT_DATA_DISPLAYMATRIX);
    const AVRational pixel = av_guess_sample_aspect_ratio(d->in, (AVStream *)s, NULL);
    const double wide = pixel.num > 0 && pixel.den > 0 ? av_q2d(pixel) : 1.0, aspect = s->codecpar->height / (MAX(s->codecpar->width, 1) * wide);
    m->is_video = true;
    m->duration = duration;
    m->quarter = quarters_of(turned ? (const int32_t *)turned->data : NULL); // phones film sideways and note how to turn it
    m->aspect = (float)(m->quarter % 2 ? 1.0 / aspect : aspect);
    d->m = media_hold(m);
    if (start(decode, d)) return give(slot, m);
    viz_fail("could not start decoding");
    decoder_free(d);
    media_drop(m);
    media_drop(m);
    return UINT64_MAX;
}

void viz_video_want(uint64_t slot, double place) {
    Media *m = isfinite(place) && place >= 0.0 ? media_at(slot) : NULL;
    if (!m) return;
    pthread_mutex_lock(&m->lock);
    while (m->is_video) {
        const double newest = m->queued ? m->queue[m->queued - 1].place : m->start;
        // Back in time, or so far ahead that decoding up to there would take longer than a jump.
        const bool behind = m->shown && place < m->shown_place - 0.05;
        // One jump ends before the next begins, and what it found is shown even if the place moved on since. Dragged or
        // played backwards, the picture would otherwise never change.
        if (!m->jump && (m->landed || !m->shown) && (behind || place > newest + 1.5)) {
            uint32_t used = 0;
            if (m->queued && floor(m->queue[0].place / m->duration) == floor(place / m->duration)) {
                give_back(m, m->shown);
                m->shown = m->queue[used++].picture;
            }
            m->landed = false;
            for (uint32_t i = used; i < m->queued; i++) give_back(m, m->queue[i].picture);
            m->queued = 0;
            m->start = place;
            m->jump = true;
            if (m->shown) m->shown_place = place;
        }
        uint32_t passed = 0;
        while (passed < m->queued && m->queue[passed].place <= place + 0.001) {
            give_back(m, m->shown);
            m->shown = m->queue[passed].picture;
            m->shown_place = m->queue[passed++].place;
        }
        m->queued -= passed;
        memmove(m->queue, m->queue + passed, m->queued * sizeof *m->queue);
        if (passed || m->jump) pthread_cond_broadcast(&m->changed);
        // Started in the middle, the first picture there can be a little late.
        if (!m->shown && m->queued > 0 && !m->jump) {
            m->shown = m->queue[0].picture;
            m->shown_place = place;
            memmove(m->queue, m->queue + 1, --m->queued * sizeof *m->queue);
            pthread_cond_broadcast(&m->changed);
        }
        // The one after the right one is known to be too late, or the right one is not there yet.
        const bool ready = m->queued > 0 && m->shown && !m->jump;
        if (ready || m->broken || !gpu.is_preview) break;
        wait_for_change(m);
    }
    pthread_mutex_unlock(&m->lock);
    media_drop(m);
}

// --- Folders ------------------------------------------------------------------------------

static int by_name(const void *a, const void *b) { return strverscmp(*(char *const *)a, *(char *const *)b); }

static char **images_in(const char *folder, uint64_t *count) {
    char **files = NULL;
    uint64_t room = 0;
    *count = 0;
    DIR *in = opendir(folder);
    for (struct dirent *found; in && (found = readdir(in));) {
        if (found->d_name[0] == '.' || !is_image_name(found->d_name)) continue;
        if (*count == room) {
            char **more = realloc(files, (room = room ? room * 2 : 64) * sizeof *files);
            if (!more) break;
            files = more;
        }
        if (asprintf(&files[*count], "%s/%s", folder, found->d_name) < 0) break;
        (*count)++;
    }
    if (in) closedir(in);
    if (files) qsort(files, *count, sizeof *files, by_name);
    return files;
}

uint64_t viz_folder_open(uint64_t owner, const uint8_t *path, size_t path_len) {
    if (path_len == 0) {
        viz_fail("no folder chosen");
        return UINT64_MAX;
    }
    char *folder = whole_path(path, path_len);
    struct stat is;
    if (!folder) return UINT64_MAX;
    uint64_t count = 0, slot = UINT64_MAX;
    char **files = NULL;
    bool known = false, same = false;
    if (stat(folder, &is) != 0 || !S_ISDIR(is.st_mode)) viz_fail("there is no folder at %.*s", (int)path_len, (const char *)path);
    else if (!(files = images_in(folder, &count))) viz_fail("there are no pictures in %.*s", (int)path_len, (const char *)path);
    else slot = place_for(owner, folder, &known);
    // The same folder may have gained pictures since.
    if (known) {
        Media *before = media_at(slot);
        same = before && before->count == count;
        for (uint64_t i = 0; same && i < count; i++) same = strcmp(before->files[i], files[i]) == 0;
        media_drop(before);
    }
    Media *m = slot != UINT64_MAX && !same ? media_new(owner, folder) : NULL;
    if (m) {
        m->files = files;
        m->count = count;
        return give(slot, m);
    }
    if (slot != UINT64_MAX && !same) {
        no_place();
        slot = UINT64_MAX;
    }
    for (uint64_t i = 0; i < count; i++) free(files[i]);
    free(files);
    free(folder);
    return slot;
}

typedef struct { Media *m; int at; const char *file; } Loading;

static void load_one(void *context) {
    Loading *l = context;
    Media *m = l->m;
    Picture *made = read_image(l->file, LARGEST_FOLDER_IMAGE);
    pthread_mutex_lock(&m->lock);
    m->loaded[l->at].picture = made; // none when it cannot be read, so it is not tried again
    m->loaded[l->at].state = READY;
    pthread_cond_broadcast(&m->changed);
    pthread_mutex_unlock(&m->lock);
    media_drop(m);
    free(l);
}

// Call with the lock held.
static Loaded *find_loaded(Media *m, uint64_t index) {
    for (int i = 0; i < LOADED; i++) if (m->loaded[i].state != EMPTY && m->loaded[i].index == index) return &m->loaded[i];
    return NULL;
}

// Call with the lock held. When there is no room the next frame asks again.
static void load_picture(Media *m, uint64_t index) {
    if (find_loaded(m, index)) return;
    for (int i = 0; i < LOADED; i++) {
        if (m->loaded[i].state != EMPTY) continue;
        Loading *l = malloc(sizeof *l);
        if (!l) return;
        *l = (Loading){media_hold(m), i, m->files[index]};
        m->loaded[i] = (Loaded){.state = LOADING, .index = index};
        if (!start(load_one, l)) {
            m->loaded[i].state = EMPTY;
            atomic_fetch_sub(&m->held, 1); // never the last one here
            free(l);
        }
        return;
    }
}

void viz_folder_want(uint64_t slot, uint64_t now, uint64_t next) {
    Media *m = media_at(slot);
    if (!m) return;
    if (m->count > 0) {
        pthread_mutex_lock(&m->lock);
        now %= m->count;
        next %= m->count;
        for (int i = 0; i < LOADED; i++) {
            Loaded *l = &m->loaded[i];
            if (l->state != READY || l->index == now || l->index == next) continue;
            picture_swap(&l->picture, NULL);
            l->state = EMPTY;
        }
        load_picture(m, now);
        load_picture(m, next);
        Loaded *l = find_loaded(m, now);
        while (gpu.is_preview && l && l->state != READY) wait_for_change(m);
        // Until it is loaded, and for one that cannot be read, the one before stays.
        if (l && l->state == READY && l->picture && l->picture != m->shown) {
            picture_swap(&m->shown, picture_hold(l->picture));
            m->aspect = (float)l->picture->height / (float)l->picture->width;
        }
        pthread_mutex_unlock(&m->lock);
    }
    media_drop(m);
}

// --- Live input ---------------------------------------------------------------------------

static const struct { uint32_t theirs; enum AVPixelFormat ours; } formats[] = {
    {SPA_VIDEO_FORMAT_BGRx, AV_PIX_FMT_BGR0}, {SPA_VIDEO_FORMAT_BGRA, AV_PIX_FMT_BGRA}, {SPA_VIDEO_FORMAT_RGBx, AV_PIX_FMT_RGB0}, {SPA_VIDEO_FORMAT_RGBA, AV_PIX_FMT_RGBA},
    {SPA_VIDEO_FORMAT_xRGB, AV_PIX_FMT_0RGB}, {SPA_VIDEO_FORMAT_ARGB, AV_PIX_FMT_ARGB}, {SPA_VIDEO_FORMAT_xBGR, AV_PIX_FMT_0BGR}, {SPA_VIDEO_FORMAT_ABGR, AV_PIX_FMT_ABGR},
    {SPA_VIDEO_FORMAT_NV12, AV_PIX_FMT_NV12}, {SPA_VIDEO_FORMAT_YUY2, AV_PIX_FMT_YUYV422}, {SPA_VIDEO_FORMAT_UYVY, AV_PIX_FMT_UYVY422}, {SPA_VIDEO_FORMAT_YVYU, AV_PIX_FMT_YVYU422},
    {SPA_VIDEO_FORMAT_I420, AV_PIX_FMT_YUV420P}, {SPA_VIDEO_FORMAT_Y42B, AV_PIX_FMT_YUV422P}, {SPA_VIDEO_FORMAT_NV21, AV_PIX_FMT_NV21},
    {SPA_VIDEO_FORMAT_RGB, AV_PIX_FMT_RGB24}, {SPA_VIDEO_FORMAT_BGR, AV_PIX_FMT_BGR24}, {SPA_VIDEO_FORMAT_GRAY8, AV_PIX_FMT_GRAY8},
};

static void on_param(void *context, uint32_t id, const struct spa_pod *param) {
    Media *m = context;
    if (id != SPA_PARAM_Format || !param) return;
    struct spa_video_info sent = {0};
    if (spa_format_parse(param, &sent.media_type, &sent.media_subtype) < 0 || sent.media_type != SPA_MEDIA_TYPE_video) return;
    const int read = sent.media_subtype == SPA_MEDIA_SUBTYPE_raw ? spa_format_video_raw_parse(param, &sent.info.raw)
                   : sent.media_subtype == SPA_MEDIA_SUBTYPE_mjpg ? spa_format_video_mjpg_parse(param, &sent.info.mjpg) : -1;
    if (read < 0) return;
    m->sent = sent;
    uint8_t room[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(room, sizeof room);
    const struct spa_pod *answer = spa_pod_builder_add_object(&b, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers,
        SPA_PARAM_BUFFERS_buffers, SPA_POD_CHOICE_RANGE_Int(4, 2, 16), SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int(1 << SPA_DATA_MemFd | 1 << SPA_DATA_MemPtr));
    pw_stream_update_params(m->end.stream, &answer, 1);
}

// Takes the newest picture out of PipeWire's hands; turning it into ours is for the thread below.
static void on_picture(void *context) {
    Media *m = context;
    struct pw_buffer *b = NULL;
    for (struct pw_buffer *newer; (newer = pw_stream_dequeue_buffer(m->end.stream)); b = newer) if (b) pw_stream_queue_buffer(m->end.stream, b);
    if (!b) return;
    const struct spa_buffer *from = b->buffer;
    size_t whole = 0;
    bool ok = from->n_datas > 0;
    const int parts = (int)MIN(from->n_datas, 4u);
    for (int i = 0; i < parts; i++) {
        const struct spa_data *d = &from->datas[i];
        ok = ok && d->data && d->chunk->size > 0 && !(d->chunk->flags & SPA_CHUNK_FLAG_CORRUPTED);
        whole += d->chunk->size;
    }
    const bool plain = m->sent.media_subtype == SPA_MEDIA_SUBTYPE_raw;
    enum AVPixelFormat format = AV_PIX_FMT_NONE;
    for (size_t i = 0; plain && i < COUNT(formats); i++) if (formats[i].theirs == m->sent.info.raw.format) format = formats[i].ours;
    if (ok && (!plain || format != AV_PIX_FMT_NONE)) {
        pthread_mutex_lock(&m->lock);
        Letter *l = &m->letter;
        // Decoders read a little past the end.
        if (l->room < whole + AV_INPUT_BUFFER_PADDING_SIZE) {
            free(l->data);
            l->room = whole + AV_INPUT_BUFFER_PADDING_SIZE;
            l->data = malloc(l->room);
            if (!l->data) l->room = 0;
        }
        l->size = 0;
        for (int i = 0; l->data && i < parts; i++) {
            const struct spa_data *d = &from->datas[i];
            const uint32_t at = MIN(d->chunk->offset, d->maxsize), size = MIN(d->chunk->size, d->maxsize - at);
            memcpy(l->data + l->size, (const uint8_t *)d->data + at, size);
            l->at[i] = l->size;
            l->stride[i] = d->chunk->stride;
            l->size += size;
        }
        if (l->data) {
            const struct spa_rectangle size = plain ? m->sent.info.raw.size : m->sent.info.mjpg.size;
            memset(l->data + l->size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
            l->parts = parts;
            l->width = (int)size.width;
            l->height = (int)size.height;
            l->format = format;
            l->range = plain && m->sent.info.raw.color_range == SPA_VIDEO_COLOR_RANGE_0_255 ? AVCOL_RANGE_JPEG : AVCOL_RANGE_UNSPECIFIED;
            l->fresh = true;
            pthread_cond_broadcast(&m->changed);
        }
        pthread_mutex_unlock(&m->lock);
    }
    pw_stream_queue_buffer(m->end.stream, b);
}

static void on_state(void *context, enum pw_stream_state before, enum pw_stream_state now, const char *problem) {
    Media *m = context;
    if (now != PW_STREAM_STATE_ERROR) return;
    pthread_mutex_lock(&m->lock);
    snprintf(m->problem, sizeof m->problem, "%s does not work: %s", m->wanted, problem ? problem : "PipeWire does not say why");
    pthread_mutex_unlock(&m->lock);
}

static const struct pw_stream_events stream_events = {PW_VERSION_STREAM_EVENTS, .state_changed = on_state, .param_changed = on_param, .process = on_picture};

// Pictures of exactly this size, or of any for 0, that still move smoothly if `smooth`.
static const struct spa_pod *wish(struct spa_pod_builder *b, bool jpeg, uint32_t width, uint32_t height, bool smooth) {
    struct spa_pod_frame whole, choice;
    spa_pod_builder_push_object(b, &whole, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
    spa_pod_builder_add(b, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype, SPA_POD_Id(jpeg ? SPA_MEDIA_SUBTYPE_mjpg : SPA_MEDIA_SUBTYPE_raw), 0);
    if (!jpeg) {
        spa_pod_builder_prop(b, SPA_FORMAT_VIDEO_format, 0);
        spa_pod_builder_push_choice(b, &choice, SPA_CHOICE_Enum, 0);
        for (size_t i = 0; i <= COUNT(formats); i++) spa_pod_builder_id(b, formats[i ? i - 1 : 0].theirs); // the first is the default
        spa_pod_builder_pop(b, &choice);
    }
    if (width) spa_pod_builder_add(b, SPA_FORMAT_VIDEO_size, SPA_POD_Rectangle(&SPA_RECTANGLE(width, height)), 0);
    else spa_pod_builder_add(b, SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&SPA_RECTANGLE(1920, 1080), &SPA_RECTANGLE(1, 1), &SPA_RECTANGLE(16384, 16384)), 0);
    spa_pod_builder_add(b, SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&SPA_FRACTION(60, 1), &SPA_FRACTION(smooth ? 24 : 0, 1), &SPA_FRACTION(1000, 1)), 0);
    return spa_pod_builder_pop(b, &whole);
}

static void connect_live(End *end) {
    Media *m = (Media *)end;
    struct pw_properties *about = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, m->kind == VIZ_LIVE_CAMERA ? "Camera" : "Production",
        PW_KEY_APP_NAME, "Livebeat", PW_KEY_NODE_NAME, "Livebeat input", PW_KEY_TARGET_OBJECT, m->target, PW_KEY_NODE_DONT_RECONNECT, "true", NULL);
    if (!(end->stream = pw_stream_new(pipe_core(), "Livebeat input", about))) return;
    pw_stream_add_listener(end->stream, (struct spa_hook *)end->hook, &stream_events, m);
    uint8_t room[4096];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(room, sizeof room);
    const struct spa_pod *all[6];
    uint32_t count = 0;
    if (m->kind == VIZ_LIVE_CAMERA) {
        // The largest picture up to full HD that still moves smoothly. Many cameras only manage that as JPEG.
        static const uint32_t sizes[2][2] = {{1920, 1080}, {1280, 720}};
        for (int i = 0; i < 2; i++) for (int jpeg = 0; jpeg < 2; jpeg++) all[count++] = wish(&b, jpeg, sizes[i][0], sizes[i][1], true);
        all[count++] = wish(&b, true, 0, 0, false);
    }
    all[count++] = wish(&b, false, 0, 0, false);
    pw_stream_connect(end->stream, PW_DIRECTION_INPUT, PW_ID_ANY, PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, all, count);
}

// What came as a frame of FFmpeg's, which still uses the letter's memory.
static bool open_letter(const Letter *l, AVFrame *f) {
    f->format = l->format;
    f->width = l->width;
    f->height = l->height;
    f->color_range = l->range;
    int usual[4];
    if (av_image_fill_linesizes(usual, l->format, l->width) < 0) return false;
    if (l->parts == 1) {
        // All parts in one piece, and the others as much wider than they need as the first.
        const int stride = l->stride[0] > 0 ? l->stride[0] : usual[0];
        for (int i = 0; i < 4; i++) f->linesize[i] = usual[0] ? (int)((int64_t)usual[i] * stride / usual[0]) : 0;
        const int needs = av_image_fill_pointers(f->data, l->format, l->height, l->data, f->linesize);
        // Some leave off what follows the last row.
        return needs > 0 && (size_t)needs <= l->size + (size_t)(stride - usual[0]);
    }
    for (int i = 0; i < l->parts; i++) {
        f->linesize[i] = l->stride[i] > 0 ? l->stride[i] : usual[i];
        f->data[i] = l->data + l->at[i];
        const int rows = i == 0 ? l->height : AV_CEIL_RSHIFT(l->height, av_pix_fmt_desc_get(l->format)->log2_chroma_h);
        const size_t end = i + 1 < l->parts ? l->at[i + 1] : l->size;
        if (l->at[i] + (size_t)f->linesize[i] * (size_t)(rows - 1) + (size_t)usual[i] > end) return false;
    }
    return true;
}

typedef struct { Media *m; uint32_t run; } Watching;

static void watch(void *context) {
    Watching *w = context;
    Media *m = w->m;
    name_thread("livebeat live");
    Letter mine = {0};
    SwsContext *with = NULL;
    AVCodecContext *jpeg = NULL;
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    pthread_mutex_lock(&m->lock);
    while (packet && frame) {
        while (!m->letter.fresh && !m->closed && m->run == w->run) pthread_cond_wait(&m->changed, &m->lock);
        if (m->closed || m->run != w->run) break;
        // The two change places, so nothing is copied and PipeWire never waits.
        const Letter theirs = m->letter;
        m->letter = mine;
        m->letter.fresh = false;
        mine = theirs;
        pthread_mutex_unlock(&m->lock);
        Picture *made = NULL;
        bool ok = true;
        if (mine.format == AV_PIX_FMT_NONE) {
            const AVCodec *codec = jpeg ? NULL : avcodec_find_decoder(AV_CODEC_ID_MJPEG);
            if (codec && (jpeg = avcodec_alloc_context3(codec)) && avcodec_open2(jpeg, codec, NULL) != 0) avcodec_free_context(&jpeg);
            packet->data = mine.data;
            packet->size = (int)mine.size;
            ok = jpeg && avcodec_send_packet(jpeg, packet) == 0 && avcodec_receive_frame(jpeg, frame) == 0;
        } else ok = open_letter(&mine, frame);
        if (ok && mine.format == AV_PIX_FMT_BGRA) made = to_picture(m, VIDEO_FORMAT, (uint32_t)frame->width, (uint32_t)frame->height, frame->data[0], (size_t)frame->linesize[0]);
        else if (ok) {
            AVFrame *plain = to_bgra(&with, frame, frame->width, frame->height);
            if (plain) made = to_picture(m, VIDEO_FORMAT, (uint32_t)plain->width, (uint32_t)plain->height, plain->data[0], (size_t)plain->linesize[0]);
            av_frame_free(&plain);
        }
        av_frame_unref(frame);
        pthread_mutex_lock(&m->lock);
        if (made && !m->closed && m->run == w->run) {
            give_back(m, m->shown);
            m->shown = made;
            m->aspect = (float)made->height / (float)made->width;
        } else picture_drop(made);
    }
    pthread_mutex_unlock(&m->lock);
    av_packet_free(&packet);
    av_frame_free(&frame);
    avcodec_free_context(&jpeg);
    sws_free_context(&with);
    free(mine.data);
    media_drop(m);
    free(w);
}

static void stop_live(Media *m) {
    ndi_shut(m->ndi); // first, as it shows pictures until then
    m->ndi = NULL;
    if (!m->running) return;
    pipe_remove(&m->end);
    pthread_mutex_lock(&m->lock);
    m->running = false;
    m->run++;
    m->problem[0] = 0;
    m->letter.fresh = false;
    picture_swap(&m->shown, NULL);
    pthread_cond_broadcast(&m->changed);
    pthread_mutex_unlock(&m->lock);
}

// On NDI's thread.
static void got_ndi(void *context, const NdiPicture *p) {
    Media *m = context;
    const size_t stride = (size_t)p->width * 4, size = stride * p->height;
    if (m->room < size) {
        free(m->pixels);
        m->pixels = malloc(size);
        m->room = m->pixels ? size : 0;
    }
    if (!m->pixels) return;
    ndi_copy(p, m->pixels, stride);
    Picture *made = to_picture(m, VIDEO_FORMAT, p->width, p->height, m->pixels, stride);
    if (!made) return;
    pthread_mutex_lock(&m->lock);
    give_back(m, m->shown);
    m->shown = made;
    m->aspect = p->aspect;
    pthread_mutex_unlock(&m->lock);
}

static void tend_ndi(Media *m, char *why, size_t cap) {
    if (!m->ndi) {
        const char *missing = ndi_missing();
        if (!missing && !(m->ndi = ndi_open(m->wanted, got_ndi, m))) missing = "NDI does not start";
        if (missing) snprintf(why, cap, "%s", missing);
    } else if (!ndi_is_there(m->ndi)) {
        pthread_mutex_lock(&m->lock);
        picture_swap(&m->shown, NULL);
        pthread_mutex_unlock(&m->lock);
        snprintf(why, cap, "%s is not sending NDI now", m->wanted);
    }
}

// Says what is wrong, or nothing.
static void tend(Media *m, char *why, size_t cap) {
    Found found;
    const bool is_camera = m->kind == VIZ_LIVE_CAMERA;
    why[0] = 0;
    if (m->kind == VIZ_LIVE_NDI) return tend_ndi(m, why, cap);
    if (!pipe_open()) {
        snprintf(why, cap, "PipeWire does not answer; is it running?");
        return;
    }
    if (!pipe_find(1u << (is_camera ? A_CAMERA : AN_APP), m->wanted, "", false, &found)) {
        stop_live(m);
        snprintf(why, cap, is_camera ? "%s is not connected" : "%s is not sending through PipeWire now", m->wanted);
        return;
    }
    pthread_mutex_lock(&m->lock);
    snprintf(why, cap, "%s", m->problem);
    const bool silent = !m->shown;
    pthread_mutex_unlock(&m->lock);
    // Plugged in anew it is another one, and after an error it may work again.
    if (m->running && (why[0] || strcmp(m->target, found.target) != 0)) stop_live(m);
    if (m->running) {
        if (silent && seconds_now() - m->since > 4.0) snprintf(why, cap, is_camera ? "%s gives no picture; another app may hold it" : "%s sends no picture", m->wanted);
        return;
    }
    memcpy(m->target, found.target, sizeof m->target);
    Watching *w = malloc(sizeof *w);
    if (w) *w = (Watching){media_hold(m), m->run};
    if (!w || !start(watch, w)) {
        if (w) media_drop(m);
        free(w);
        return;
    }
    m->running = true;
    m->since = seconds_now();
    m->end.connect = connect_live;
    pipe_add(&m->end);
}

// A made-up face in front of a wall, for previews: they never touch the real thing.
static Picture *stand_in(void) {
    enum { W = 640, H = 360 };
    uint8_t *pixels = malloc(W * H * 4), *to = pixels;
    if (!pixels) return NULL;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++, to += 4) {
            const float dx = (x - W / 2) / 62.0f, head = dx * dx + (y - 140) / 82.0f * ((y - 140) / 82.0f);
            const float sx = (x - W / 2) / 170.0f, body = sx * sx + (y - H) / 130.0f * ((y - H) / 130.0f);
            const float shade = 0.75f + 0.25f * (float)(W - x) / W;
            float r = 40, g = 44, b = 60;
            if (body < 1.0f) r = 70, g = 60, b = 130;
            if (head < 1.0f) r = 225, g = 170, b = 140;
            to[0] = (uint8_t)(b * shade), to[1] = (uint8_t)(g * shade), to[2] = (uint8_t)(r * shade), to[3] = 255;
        }
    }
    Picture *made = picture_make(VIDEO_FORMAT, W, H, FOR_SHADERS, pixels, W * 4);
    free(pixels);
    return made;
}

uint64_t viz_live_open(uint32_t kind, const uint8_t *name, size_t name_len) {
    if (name_len == 0) {
        viz_fail(kind == VIZ_LIVE_CAMERA ? "no camera chosen" : "no source chosen");
        return UINT64_MAX;
    }
    char *path = text_of(name, name_len);
    // One for all the nodes that show it, whichever scene they are in.
    const uint64_t owner = LIVE - kind;
    bool known = false;
    const uint64_t slot = path ? place_for(owner, path, &known) : UINT64_MAX;
    if (known || slot == UINT64_MAX) {
        free(path);
        return slot;
    }
    Media *m = media_new(owner, path);
    char why[256];
    if (!m || !(m->wanted = strdup(path))) {
        if (m) media_drop(m);
        else free(path);
        no_place();
        return UINT64_MAX;
    }
    m->kind = kind;
    if (gpu.is_preview) {
        m->shown = stand_in();
        m->aspect = 360.0f / 640.0f;
    } else tend(m, why, sizeof why);
    return give(slot, m);
}

uint64_t viz_live_tend(uint64_t slot, uint8_t *out, size_t cap) {
    Media *m = media_at(slot);
    char why[256] = {0};
    if (m && m->wanted && !gpu.is_preview) tend(m, why, sizeof why);
    media_drop(m);
    return give_text(why, out, cap);
}

uint64_t viz_live_names(uint32_t kind, uint8_t *out, size_t cap) {
    if (kind == VIZ_LIVE_NDI) {
        char all[8192];
        ndi_names(all, sizeof all);
        return give_text(all, out, cap);
    }
    char *names = pipe_open() ? pipe_names(1u << (kind == VIZ_LIVE_CAMERA ? A_CAMERA : AN_APP), "", "\n") : NULL;
    const size_t len = give_text(names, out, cap);
    free(names);
    return MIN(len, cap);
}

// --- All of them --------------------------------------------------------------------------

void viz_media_info(uint64_t slot, float *out, size_t cap) {
    if (cap < 4) return;
    memset(out, 0, 4 * sizeof *out);
    Media *m = media_at(slot);
    if (!m) return;
    pthread_mutex_lock(&m->lock);
    out[0] = m->shown ? m->aspect : 0.0f;
    out[1] = (float)m->quarter;
    out[2] = (float)m->duration;
    out[3] = (float)m->count;
    pthread_mutex_unlock(&m->lock);
    media_drop(m);
}

void viz_media_keep(uint64_t slots) {
    for (int i = 0; i < VIZ_MEDIA; i++) {
        if (slots >> (i + VIZ_IMAGES) & 1) continue;
        pthread_mutex_lock(&media_lock);
        Media *m = media[i];
        media[i] = NULL;
        pthread_mutex_unlock(&media_lock);
        if (!m) continue;
        if (m->wanted) stop_live(m);
        pthread_mutex_lock(&m->lock);
        m->closed = true;
        pthread_cond_broadcast(&m->changed);
        pthread_mutex_unlock(&m->lock);
        media_drop(m);
    }
}

Picture *media_picture(int index) {
    Media *m = media_at((uint64_t)index + VIZ_IMAGES);
    if (!m) return NULL;
    pthread_mutex_lock(&m->lock);
    Picture *p = picture_hold(m->shown);
    pthread_mutex_unlock(&m->lock);
    media_drop(m);
    return p;
}
