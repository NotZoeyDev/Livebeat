#include "ndi.h"
#include "sound.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// What differs between the systems: locks, threads and libraries. `bell_wait` waits for at most `ms`.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NDI_LIBRARY L"Processing.NDI.Lib.x64.dll"
#include <windows.h>
#include <process.h>

typedef SRWLOCK Lock;
typedef CONDITION_VARIABLE Bell;
typedef HANDLE Thread;
#define LOCK_INIT SRWLOCK_INIT
#define BELL_INIT CONDITION_VARIABLE_INIT
#define lock_take AcquireSRWLockExclusive
#define lock_leave ReleaseSRWLockExclusive
#define bell_ring WakeConditionVariable
#define THREAD static unsigned __stdcall
static void bell_wait(Bell *bell, Lock *lock, int ms) { SleepConditionVariableSRW(bell, lock, (DWORD)ms, 0); }
static bool thread_start(Thread *thread, unsigned(__stdcall *run)(void *), void *context) { return (*thread = (HANDLE)_beginthreadex(NULL, 0, run, context, 0, NULL)) != 0; }
static void thread_join(Thread thread) {
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
}
static void thread_name(const char *name) {
    wchar_t wide[32] = {0};
    for (int i = 0; name[i] && i < 31; i++) wide[i] = (wchar_t)name[i];
    SetThreadDescription(GetCurrentThread(), wide);
}
static uint64_t now_ms(void) { return GetTickCount64(); }
static void nap(int ms) { Sleep((DWORD)ms); }
static void *symbol_in(const wchar_t *path) {
    HMODULE library = LoadLibraryExW(path, NULL, wcschr(path, L'\\') ? LOAD_WITH_ALTERED_SEARCH_PATH : 0);
    return library ? (void *)GetProcAddress(library, "NDIlib_v5_load") : NULL;
}
static void *find_library(void) {
    static const wchar_t *const places[] = {L"NDI_RUNTIME_DIR_V6", L"NDI_RUNTIME_DIR_V5"};
    void *found = NULL;
    for (int i = 0; i < 2 && !found; i++) {
        wchar_t path[MAX_PATH + 64];
        const DWORD len = GetEnvironmentVariableW(places[i], path, MAX_PATH);
        if (len == 0 || len >= MAX_PATH) continue;
        _snwprintf(path + len, 64, L"%ls" NDI_LIBRARY, path[len - 1] == L'\\' ? L"" : L"\\");
        found = symbol_in(path);
    }
    return found ? found : symbol_in(NDI_LIBRARY);
}
#else
#include <dlfcn.h>
#include <pthread.h>
#include <time.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

typedef pthread_mutex_t Lock;
typedef pthread_cond_t Bell;
typedef pthread_t Thread;
#define LOCK_INIT PTHREAD_MUTEX_INITIALIZER
#define BELL_INIT PTHREAD_COND_INITIALIZER
#define lock_take pthread_mutex_lock
#define lock_leave pthread_mutex_unlock
#define bell_ring pthread_cond_signal
#define THREAD static void *
static void bell_wait(Bell *bell, Lock *lock, int ms) {
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_nsec += (long)ms * 1000000;
    until.tv_sec += until.tv_nsec / 1000000000;
    until.tv_nsec %= 1000000000;
    pthread_cond_timedwait(bell, lock, &until);
}
static bool thread_start(Thread *thread, void *(*run)(void *), void *context) { return pthread_create(thread, NULL, run, context) == 0; }
static void thread_join(Thread thread) { pthread_join(thread, NULL); }
static void thread_name(const char *name) {
#ifdef __APPLE__
    pthread_setname_np(name);
#else
    prctl(PR_SET_NAME, name);
#endif
}
static uint64_t now_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
}
static void nap(int ms) { nanosleep(&(struct timespec){.tv_nsec = ms * 1000000L}, NULL); }
static void *symbol_in(const char *path) {
    void *library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    return library ? dlsym(library, "NDIlib_v5_load") : NULL;
}
static void *find_library(void) {
#ifdef __APPLE__
    static const char *const names[] = {"libndi.dylib"};
#else
    static const char *const names[] = {"libndi.so.6", "libndi.so.5"};
#endif
    // The last one is wherever the system looks.
    const char *const places[] = {getenv("NDI_RUNTIME_DIR_V6"), getenv("NDI_RUNTIME_DIR_V5"), "/usr/local/lib", ""};
    for (size_t i = 0; i < sizeof places / sizeof *places; i++) {
        for (size_t n = 0; places[i] && n < sizeof names / sizeof *names; n++) {
            char path[1024];
            snprintf(path, sizeof path, "%s%s%s", places[i], places[i][0] ? "/" : "", names[n]);
            void *found = symbol_in(path);
            if (found) return found;
        }
    }
    return NULL;
}
#endif

#include "ndi/Processing.NDI.Lib.h"

// --- The library --------------------------------------------------------------------------

static const NDIlib_v5 *ndi; // main thread; others start after it is there
static const char *missing = "";

// Someone can install it while the app runs, so this looks again every few seconds. Main thread.
static bool ready(void) {
    enum { AGAIN_MS = 3000 };
    static uint64_t looked;
    if (ndi) return true;
    if (looked && now_ms() - looked < AGAIN_MS) return false;
    looked = now_ms();
    const NDIlib_v5 *(*load)(void) = (const NDIlib_v5 *(*)(void))find_library();
    const NDIlib_v5 *found = load ? load() : NULL;
    if (found && found->initialize()) ndi = found;
    missing = ndi ? NULL : found ? "NDI does not run on this processor" : "NDI is not installed";
    return ndi;
}

const char *ndi_missing(void) { return ready() ? NULL : missing; }

uint64_t viz_ndi_link(uint8_t *out, size_t cap) {
    const size_t len = strlen(NDILIB_REDIST_URL);
    memcpy(out, NDILIB_REDIST_URL, len < cap ? len : cap);
    return len;
}

// --- Out ----------------------------------------------------------------------------------

static Lock lock = LOCK_INIT; // guards the two below
static NdiFrame waiting;
static bool has_waiting;
static Bell bell = BELL_INIT;
static NDIlib_send_instance_t sender; // changed while its thread does not run
static atomic_bool sending;
static atomic_int watching;
static Thread send_thread, sound_thread;
static atomic_bool with_sound;
static char sent_as[256]; // the name it was asked for

bool ndi_wants(void) { return atomic_load_explicit(&watching, memory_order_relaxed) > 0; }

void ndi_give(NdiFrame frame) {
    NdiFrame old = frame;
    lock_take(&lock);
    bool drop = true;
    if (atomic_load(&sending)) {
        drop = has_waiting;
        old = waiting;
        waiting = frame;
        has_waiting = true;
        bell_ring(&bell);
    }
    lock_leave(&lock);
    if (drop) old.done(old.context);
}

THREAD send_all(void *unused) {
    enum { LOOK_MS = 200 };
    (void)unused;
    thread_name("livebeat ndi");
    uint64_t looked = 0;
    while (atomic_load(&sending)) {
        if (now_ms() - looked >= LOOK_MS) {
            looked = now_ms();
            atomic_store(&watching, ndi->send_get_no_connections(sender, 0));
        }
        lock_take(&lock);
        if (!has_waiting && atomic_load(&sending)) bell_wait(&bell, &lock, LOOK_MS);
        const bool has = has_waiting;
        const NdiFrame f = waiting;
        has_waiting = false;
        lock_leave(&lock);
        if (!has) continue;
        NDIlib_video_frame_v2_t v = {
            .xres = (int)f.width, .yres = (int)f.height, .FourCC = NDIlib_FourCC_video_type_BGRX, .frame_rate_N = (int)f.fps * 1000, .frame_rate_D = 1000,
            .frame_format_type = NDIlib_frame_format_type_progressive, .timecode = NDIlib_send_timecode_synthesize, .p_data = (uint8_t *)f.pixels, .line_stride_in_bytes = (int)f.stride,
        };
        ndi->send_send_video_v2(sender, &v); // reads the frame before it returns
        f.done(f.context);
    }
    return 0;
}

// What is heard goes out on its own, a little at a time, as the pictures can take long.
THREAD send_sound(void *unused) {
    enum { MOST = 1024 };
    (void)unused;
    thread_name("livebeat ndi sound");
    uint64_t at = 0;
    while (atomic_load(&sending)) {
        static float heard[MOST][2], apart[2][MOST];
        if (!ndi_wants() || !atomic_load(&with_sound)) {
            at = 0;
            nap(50);
            continue;
        }
        const uint32_t count = heard_since(&at, heard, MOST);
        if (count == 0) {
            nap(5);
            continue;
        }
        for (uint32_t f = 0; f < count; f++) apart[0][f] = heard[f][0], apart[1][f] = heard[f][1];
        NDIlib_audio_frame_v3_t a = {
            .sample_rate = (int)lroundf(viz_audio_rate()), .no_channels = 2, .no_samples = (int)count, .timecode = NDIlib_send_timecode_synthesize,
            .FourCC = NDIlib_FourCC_audio_type_FLTP, .p_data = (uint8_t *)apart, .channel_stride_in_bytes = (int)sizeof apart[0],
        };
        ndi->send_send_audio_v3(sender, &a); // reads it before it returns
    }
    return 0;
}

void ndi_stop(void) {
    if (!sender) return;
    atomic_store(&sending, false);
    lock_take(&lock);
    bell_ring(&bell);
    lock_leave(&lock);
    thread_join(send_thread);
    thread_join(sound_thread);
    atomic_store(&watching, 0);
    // One can have come in the meantime.
    lock_take(&lock);
    const bool has = has_waiting;
    const NdiFrame f = waiting;
    has_waiting = false;
    lock_leave(&lock);
    if (has) f.done(f.context);
    ndi->send_destroy(sender);
    sender = NULL;
}

uint64_t viz_ndi_send(const uint8_t *name, size_t name_len, uint32_t sound, uint8_t *out, size_t cap) {
    atomic_store(&with_sound, sound != 0);
    char wanted[sizeof sent_as] = {0};
    memcpy(wanted, name, name_len < sizeof wanted - 1 ? name_len : sizeof wanted - 1);
    if (sender && strcmp(wanted, sent_as) != 0) ndi_stop();
    if (!wanted[0]) return 0;
    const char *why = ndi_missing();
    if (!why && !sender) {
        // The picture keeps its own time, so NDI does not have to.
        const NDIlib_send_create_t about = {.p_ndi_name = wanted, .clock_video = false, .clock_audio = false};
        sender = ndi->send_create(&about);
        strcpy(sent_as, wanted);
        atomic_store(&sending, true);
        if (!sender) why = "NDI does not start; another program may send under the same name";
        else {
            const bool pictures = thread_start(&send_thread, send_all, NULL), all = pictures && thread_start(&sound_thread, send_sound, NULL);
            if (!all) {
                atomic_store(&sending, false);
                if (pictures) thread_join(send_thread);
                ndi->send_destroy(sender);
                sender = NULL;
                why = "NDI does not start";
            }
        }
        if (!sender) atomic_store(&sending, false);
    }
    const size_t len = why ? strlen(why) : 0;
    memcpy(out, why ? why : "", len < cap ? len : cap);
    return len;
}

uint64_t viz_ndi_watching(void) { return (uint64_t)atomic_load(&watching); }

// --- In -----------------------------------------------------------------------------------

struct NdiInput {
    NDIlib_recv_instance_t from;
    void (*got)(void *context, const NdiPicture *picture);
    void *context;
    atomic_bool open;
    Thread thread;
    char name[];
};

THREAD receive_all(void *context) {
    enum { WAIT_MS = 20 }; // also how long `ndi_shut` can take
    NdiInput *in = context;
    thread_name("livebeat ndi in");
    while (atomic_load(&in->open)) {
        NDIlib_video_frame_v2_t v;
        NDIlib_audio_frame_v3_t a;
        const NDIlib_frame_type_e what = ndi->recv_capture_v3(in->from, &v, &a, NULL, WAIT_MS);
        if (what == NDIlib_frame_type_audio) {
            if (a.FourCC == NDIlib_FourCC_audio_type_FLTP && a.p_data && a.no_samples > 0 && a.no_channels > 0 && a.sample_rate > 0) {
                live_put(in->name, (const float *)a.p_data, (size_t)a.channel_stride_in_bytes, (uint32_t)a.no_channels, (uint32_t)a.no_samples, (uint32_t)a.sample_rate);
            }
            ndi->recv_free_audio_v3(in->from, &a);
        }
        if (what != NDIlib_frame_type_video) continue;
        const bool clear = v.FourCC == NDIlib_FourCC_video_type_BGRA;
        if (v.p_data && v.xres > 0 && v.yres > 0 && (clear || v.FourCC == NDIlib_FourCC_video_type_BGRX)) {
            const NdiPicture p = {
                .pixels = v.p_data, .stride = v.line_stride_in_bytes > 0 ? (size_t)v.line_stride_in_bytes : (size_t)v.xres * 4, .width = (uint32_t)v.xres, .height = (uint32_t)v.yres,
                .aspect = v.picture_aspect_ratio > 0.0f ? 1.0f / v.picture_aspect_ratio : (float)v.yres / (float)v.xres, .clear = clear,
            };
            in->got(in->context, &p);
        }
        ndi->recv_free_video_v2(in->from, &v);
    }
    return 0;
}

NdiInput *ndi_open(const char *name, void (*got)(void *context, const NdiPicture *picture), void *context) {
    if (!ready()) return NULL;
    NdiInput *in = calloc(1, sizeof *in + strlen(name) + 1);
    if (!in) return NULL;
    strcpy(in->name, name);
    const NDIlib_recv_create_v3_t about = {
        .source_to_connect_to = {.p_ndi_name = name}, .color_format = NDIlib_recv_color_format_BGRX_BGRA, .bandwidth = NDIlib_recv_bandwidth_highest, .allow_video_fields = false, .p_ndi_recv_name = "Livebeat",
    };
    in->from = ndi->recv_create_v3(&about);
    in->got = got;
    in->context = context;
    atomic_init(&in->open, true);
    if (in->from && thread_start(&in->thread, receive_all, in)) return in;
    if (in->from) ndi->recv_destroy(in->from);
    free(in);
    return NULL;
}

void ndi_shut(NdiInput *in) {
    if (!in) return;
    atomic_store(&in->open, false);
    thread_join(in->thread);
    ndi->recv_destroy(in->from);
    free(in);
}

bool ndi_is_there(NdiInput *in) { return ndi->recv_get_no_connections(in->from) > 0; }

// A colour of sRGB times an alpha in linear light, which is what the picture is read as.
static uint8_t (*premultiplied(void))[256] {
    static uint8_t table[256][256];
    static atomic_bool made;
    if (atomic_load(&made)) return table;
    for (int c = 0; c < 256; c++) {
        const double s = c / 255.0, light = s <= 0.04045 ? s / 12.92 : pow((s + 0.055) / 1.055, 2.4);
        for (int a = 0; a < 256; a++) {
            const double l = light * a / 255.0;
            table[a][c] = (uint8_t)lround(255.0 * (l <= 0.0031308 ? l * 12.92 : 1.055 * pow(l, 1.0 / 2.4) - 0.055));
        }
    }
    atomic_store(&made, true); // two at once write the same
    return table;
}

void ndi_copy(const NdiPicture *p, void *to, size_t stride) {
    uint8_t (*const table)[256] = p->clear ? premultiplied() : NULL;
    for (uint32_t y = 0; y < p->height; y++) {
        const uint8_t *from = p->pixels + (size_t)y * p->stride;
        uint8_t *row = (uint8_t *)to + (size_t)y * stride;
        memcpy(row, from, (size_t)p->width * 4);
        if (!p->clear) {
            for (uint32_t x = 0; x < p->width; x++) row[x * 4 + 3] = 255;
            continue;
        }
        for (uint32_t x = 0; x < p->width; x++) {
            uint8_t *at = row + x * 4;
            if (at[3] == 255) continue;
            for (int c = 0; c < 3; c++) at[c] = table[at[3]][at[c]];
        }
    }
}

void ndi_names(char *out, size_t cap) {
    static NDIlib_find_instance_t finder; // goes on looking, as it takes a while to hear of all
    out[0] = 0;
    if (!ready()) return;
    if (!finder) finder = ndi->find_create_v2(&(NDIlib_find_create_t){.show_local_sources = true});
    if (!finder) return;
    uint32_t count = 0;
    const NDIlib_source_t *all = ndi->find_get_current_sources(finder, &count);
    const NDIlib_source_t *own = sender ? ndi->send_get_source_name(sender) : NULL;
    size_t used = 0;
    for (uint32_t i = 0; i < count; i++) {
        const char *name = all[i].p_ndi_name;
        if (!name || (own && own->p_ndi_name && strcmp(name, own->p_ndi_name) == 0) || used + strlen(name) + 2 > cap) continue;
        used += (size_t)snprintf(out + used, cap - used, "%s%s", used ? "\n" : "", name);
    }
}
