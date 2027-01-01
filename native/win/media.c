// Pictures from elsewhere: folders of images, videos and cameras through Media Foundation, and other apps through
// Spout. The twin of ../mac/media.m.
#include "win.h"

#include <math.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <process.h>
#include <shlwapi.h>
#include <stdatomic.h>
#include <stdio.h>

#include "spout.h"
#include "../ndi.h"

enum { QUEUED_FRAMES = 8, SPARES = 4, LARGEST_FOLDER_IMAGE = 2560, LOADED = 8, VIDEO = MF_SOURCE_READER_FIRST_VIDEO_STREAM };
static const uint64_t LIVE = UINT64_MAX; // less its kind, who owns a live input: all nodes that show it

typedef struct { Picture picture; double place; } Decoded; // on a line that runs on through every repeat
typedef struct { enum { EMPTY, LOADING, READY } state; uint64_t index; Picture picture; } Loaded;

typedef struct {
    atomic_int held; // by the table, and by every thread that works on it
    uint64_t owner;
    wchar_t *path;
    SRWLOCK lock;
    CONDITION_VARIABLE changed;
    Picture shown;
    float aspect;
    double duration;
    bool closed;
    // Video
    bool is_video;
    Decoded queue[QUEUED_FRAMES];
    uint32_t queued;
    Picture spare[SPARES]; // to decode the next ones into
    double start, shown_place;
    bool jump, landed, broken; // `landed`: a picture came since the last jump
    // Folder
    wchar_t **files;
    uint64_t count, now;
    Loaded loaded[LOADED];
    // Camera, Spout or NDI source, by the name the user picked. Tended on the main thread.
    char *wanted;
    uint32_t kind; // VIZ_LIVE_...
    bool running; // its thread is at work
    double since; // it was started
    char problem[256];
    uint32_t run; // counts the starts, so a thread knows when it is no longer wanted
    SpoutEnd *receiver; // used and changed with the context held
    Picture received;
    NdiInput *ndi;
    uint8_t *pixels; // of the last NDI picture, on NDI's thread only
    size_t room;
} Media;

static Media *media[VIZ_MEDIA];
static SRWLOCK media_lock = SRWLOCK_INIT; // guards the table, not what is in it

static Media *media_new(uint64_t owner, wchar_t *path) {
    Media *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    atomic_init(&m->held, 1);
    m->owner = owner;
    m->path = path;
    m->aspect = 1.0f;
    InitializeSRWLock(&m->lock);
    InitializeConditionVariable(&m->changed);
    return m;
}

static Media *media_hold(Media *m) {
    if (m) atomic_fetch_add(&m->held, 1);
    return m;
}

static void media_drop(Media *m) {
    if (!m || atomic_fetch_sub(&m->held, 1) > 1) return;
    picture_free(&m->shown);
    picture_free(&m->received);
    for (uint32_t i = 0; i < m->queued; i++) picture_free(&m->queue[i].picture);
    for (int i = 0; i < SPARES; i++) picture_free(&m->spare[i]);
    for (int i = 0; i < LOADED; i++) picture_free(&m->loaded[i].picture);
    for (uint64_t i = 0; i < m->count; i++) free(m->files[i]);
    free(m->files);
    free(m->pixels);
    free(m->wanted);
    free(m->path);
    free(m);
}

// Held for the caller.
static Media *media_at(uint64_t slot) {
    if (slot < VIZ_IMAGES || slot >= VIZ_IMAGES + VIZ_MEDIA) return NULL;
    AcquireSRWLockShared(&media_lock);
    Media *m = media_hold(media[slot - VIZ_IMAGES]);
    ReleaseSRWLockShared(&media_lock);
    return m;
}

// The slot for a new medium, or that of the same one opened before.
static uint64_t place_for(uint64_t owner, const wchar_t *path, bool *known) {
    uint64_t slot = UINT64_MAX;
    *known = false;
    AcquireSRWLockShared(&media_lock);
    for (int i = VIZ_MEDIA - 1; i >= 0; i--) {
        if (media[i] && media[i]->owner == owner && _wcsicmp(media[i]->path, path) == 0) {
            *known = true;
            slot = (uint64_t)i + VIZ_IMAGES;
            break;
        }
        if (!media[i]) slot = (uint64_t)i + VIZ_IMAGES;
    }
    ReleaseSRWLockShared(&media_lock);
    if (slot == UINT64_MAX) viz_fail("%d videos, folders and live inputs are open already; remove one first", VIZ_MEDIA);
    return slot;
}

static uint64_t give(uint64_t slot, Media *m) {
    AcquireSRWLockExclusive(&media_lock);
    Media *before = media[slot - VIZ_IMAGES];
    media[slot - VIZ_IMAGES] = m;
    ReleaseSRWLockExclusive(&media_lock);
    media_drop(before);
    return slot;
}

static void no_place(void) { viz_fail("out of memory"); }

// Until the wanted picture is there, wait for it: only previews do, as the show must go on.
static void wait_for_change(Media *m) { SleepConditionVariableSRW(&m->changed, &m->lock, 2000, 0); }

// --- Media Foundation ---------------------------------------------------------------------

static IMFDXGIDeviceManager *decoding; // lends our device to the decoders
static ID3D11Device *decoding_with;
static SRWLOCK decoding_lock = SRWLOCK_INIT;

// Reads the pictures of a file or camera as BGRA, decoded and converted on the graphics card where it can.
static IMFAttributes *reader_wishes(bool live) {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    BOOL first = FALSE;
    if (InitOnceBeginInitialize(&once, 0, &first, NULL) && first) {
        MFStartup(MF_VERSION, MFSTARTUP_LITE);
        InitOnceComplete(&once, 0, NULL);
    }
    IMFAttributes *wishes = NULL;
    if (FAILED(MFCreateAttributes(&wishes, 5))) return NULL;
    AcquireSRWLockExclusive(&decoding_lock);
    if (decoding_with != win.device) {
        UINT token = 0;
        RELEASE(decoding);
        decoding_with = NULL;
        if (SUCCEEDED(MFCreateDXGIDeviceManager(&token, &decoding)) && SUCCEEDED(IMFDXGIDeviceManager_ResetDevice(decoding, (IUnknown *)win.device, token))) decoding_with = win.device;
        else RELEASE(decoding);
    }
    if (decoding) IMFAttributes_SetUnknown(wishes, &MF_SOURCE_READER_D3D_MANAGER, (IUnknown *)decoding);
    ReleaseSRWLockExclusive(&decoding_lock);
    IMFAttributes_SetUINT32(wishes, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    IMFAttributes_SetUINT32(wishes, &MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
    if (live) IMFAttributes_SetUINT32(wishes, &MF_LOW_LATENCY, TRUE);
    return wishes;
}

static HRESULT ask_for_bgra(IMFSourceReader *reader) {
    IMFMediaType *wanted = NULL;
    HRESULT hr = MFCreateMediaType(&wanted);
    if (SUCCEEDED(hr)) hr = IMFMediaType_SetGUID(wanted, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = IMFMediaType_SetGUID(wanted, &MF_MT_SUBTYPE, &MFVideoFormat_RGB32);
    if (SUCCEEDED(hr)) hr = IMFSourceReader_SetCurrentMediaType(reader, VIDEO, NULL, wanted);
    RELEASE(wanted);
    return hr;
}

typedef struct { uint32_t width, height; float aspect; } Shape;

static bool pair_of(IMFMediaType *type, const GUID *key, uint32_t *a, uint32_t *b) {
    UINT64 both = 0;
    if (FAILED(IMFMediaType_GetUINT64(type, key, &both))) return false;
    *a = (uint32_t)(both >> 32);
    *b = (uint32_t)both;
    return *a > 0 && *b > 0;
}

// How large the picture is without the padding decoders add. What a phone filmed sideways is upright here already.
static bool shape_of(IMFSourceReader *reader, Shape *s) {
    IMFMediaType *type = NULL;
    *s = (Shape){0};
    bool ok = SUCCEEDED(IMFSourceReader_GetCurrentMediaType(reader, VIDEO, &type)) && pair_of(type, &MF_MT_FRAME_SIZE, &s->width, &s->height);
    if (ok) {
        MFVideoArea area;
        uint32_t across = 1, down = 1;
        if (SUCCEEDED(IMFMediaType_GetBlob(type, &MF_MT_MINIMUM_DISPLAY_APERTURE, (UINT8 *)&area, sizeof area, NULL)) && area.Area.cx > 0 && area.Area.cy > 0) {
            s->width = MIN(s->width, (uint32_t)area.Area.cx);
            s->height = MIN(s->height, (uint32_t)area.Area.cy);
        }
        pair_of(type, &MF_MT_PIXEL_ASPECT_RATIO, &across, &down);
        s->aspect = (float)((double)s->height * down / ((double)s->width * across));
    }
    RELEASE(type);
    return ok;
}

// A picture that is read as the sRGB it is, of the size and kind wanted: a spare one or a new one.
static bool spare_picture(Media *m, uint32_t width, uint32_t height, DXGI_FORMAT stored, DXGI_FORMAT read, Picture *to) {
    *to = (Picture){0};
    AcquireSRWLockExclusive(&m->lock);
    for (int i = 0; i < SPARES && !to->view; i++) {
        Picture *p = &m->spare[i];
        if (!p->view) continue;
        D3D11_TEXTURE2D_DESC is;
        ID3D11Texture2D_GetDesc(p->texture, &is);
        if (is.Width == width && is.Height == height && is.Format == stored) {
            *to = *p;
            *p = (Picture){0};
        } else picture_free(p);
    }
    ReleaseSRWLockExclusive(&m->lock);
    if (to->view) return true;
    D3D11_TEXTURE2D_DESC wanted = {.Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1, .Format = stored, .SampleDesc.Count = 1, .BindFlags = D3D11_BIND_SHADER_RESOURCE};
    ID3D11Texture2D *texture = NULL;
    const bool ok = SUCCEEDED(ID3D11Device_CreateTexture2D(win.device, &wanted, NULL, &texture)) && picture_view(to, texture, read);
    RELEASE(texture);
    return ok;
}

// With the lock held. A frame being drawn may still show it: the card does things in order, so what is decoded into
// it later cannot reach that frame.
static void give_back(Media *m, Picture *p) {
    for (int i = 0; i < SPARES && p->view; i++) {
        if (m->spare[i].view) continue;
        m->spare[i] = *p;
        *p = (Picture){0};
    }
    picture_free(p);
}

static bool to_picture(Media *m, IMFSample *sample, const Shape *shape, Picture *to) {
    *to = (Picture){0};
    IMFMediaBuffer *buffer = NULL;
    IMFDXGIBuffer *on_card = NULL;
    ID3D11Texture2D *decoded = NULL;
    IMF2DBuffer *rows = NULL;
    BYTE *first = NULL;
    LONG stride = 0;
    const D3D11_BOX part = {0, 0, 0, shape->width, shape->height, 1};
    bool ok = SUCCEEDED(IMFSample_GetBufferByIndex(sample, 0, &buffer));
    if (ok && SUCCEEDED(IMFMediaBuffer_QueryInterface(buffer, &IID_IMFDXGIBuffer, (void **)&on_card))
        && SUCCEEDED(IMFDXGIBuffer_GetResource(on_card, &IID_ID3D11Texture2D, (void **)&decoded))) {
        UINT place = 0;
        D3D11_TEXTURE2D_DESC is;
        IMFDXGIBuffer_GetSubresourceIndex(on_card, &place);
        ID3D11Texture2D_GetDesc(decoded, &is);
        const bool with_alpha = is.Format == DXGI_FORMAT_B8G8R8A8_UNORM;
        ok = (with_alpha || is.Format == DXGI_FORMAT_B8G8R8X8_UNORM)
          && spare_picture(m, shape->width, shape->height, with_alpha ? DXGI_FORMAT_B8G8R8A8_TYPELESS : DXGI_FORMAT_B8G8R8X8_TYPELESS,
                           with_alpha ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, to);
        if (ok) {
            EnterCriticalSection(&win.context_lock);
            ID3D11DeviceContext_CopySubresourceRegion(win.context, (ID3D11Resource *)to->texture, 0, 0, 0, 0, (ID3D11Resource *)decoded, place, &part);
            LeaveCriticalSection(&win.context_lock);
        }
    } else if (ok) {
        ok = SUCCEEDED(IMFMediaBuffer_QueryInterface(buffer, &IID_IMF2DBuffer, (void **)&rows)) && SUCCEEDED(IMF2DBuffer_Lock2D(rows, &first, &stride));
        if (ok) {
            // Rows may come bottom first, which the card cannot copy.
            uint8_t *turned = NULL;
            const uint32_t row = shape->width * 4;
            if (stride < 0 && (turned = malloc((size_t)row * shape->height))) for (uint32_t y = 0; y < shape->height; y++) memcpy(turned + (size_t)y * row, first + (ptrdiff_t)y * stride, row);
            ok = (stride > 0 || turned) && spare_picture(m, shape->width, shape->height, DXGI_FORMAT_B8G8R8X8_TYPELESS, DXGI_FORMAT_B8G8R8X8_UNORM_SRGB, to);
            if (ok) {
                EnterCriticalSection(&win.context_lock);
                ID3D11DeviceContext_UpdateSubresource(win.context, (ID3D11Resource *)to->texture, 0, NULL, turned ? turned : first, turned ? row : (UINT)stride, 0);
                LeaveCriticalSection(&win.context_lock);
            }
            free(turned);
            IMF2DBuffer_Unlock2D(rows);
        }
    }
    RELEASE(rows);
    RELEASE(decoded);
    RELEASE(on_card);
    RELEASE(buffer);
    return ok;
}

// --- Videos -------------------------------------------------------------------------------

typedef struct {
    Media *m;
    IMFSourceReader *reader;
    Shape shape;
    LONGLONG origin; // when the first picture comes, which many files put a little after 0
} Decoder;

// Reads the video from `from` to its end into the queue. Returns when it ends, when another
// place is wanted, or when the video goes away. `repeat` is how often it played through before.
static void read_through(Decoder *d, double repeat, double from) {
    Media *m = d->m;
    PROPVARIANT to = {.vt = VT_I8, .hVal.QuadPart = from > 0.0 ? d->origin + (LONGLONG)(from * 1e7) : 0};
    HRESULT hr = IMFSourceReader_SetCurrentPosition(d->reader, &GUID_NULL, &to);
    uint32_t frames = 0;
    while (SUCCEEDED(hr)) {
        DWORD flags = 0;
        LONGLONG at = 0, lasts = 0;
        IMFSample *sample = NULL;
        hr = IMFSourceReader_ReadSample(d->reader, VIDEO, 0, NULL, &flags, &at, &sample);
        if (FAILED(hr) || flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR)) {
            RELEASE(sample);
            break;
        }
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) shape_of(d->reader, &d->shape);
        if (!sample) continue;
        if (FAILED(IMFSample_GetSampleDuration(sample, &lasts))) lasts = 0;
        if (from == 0.0 && frames == 0) d->origin = at;
        at -= d->origin;
        // Decoding starts at a whole picture before the place, and those up to there are not shown.
        Decoded next = {.place = repeat * m->duration + MAX((double)at / 1e7, 0.0)};
        const bool early = from > 0.0 && (double)(at + lasts) / 1e7 <= from + 1e-4;
        const bool made = !early && to_picture(m, sample, &d->shape, &next.picture);
        RELEASE(sample);
        AcquireSRWLockExclusive(&m->lock);
        while (made && m->queued >= QUEUED_FRAMES && !m->closed && !m->jump) SleepConditionVariableSRW(&m->changed, &m->lock, INFINITE, 0);
        const bool stop = m->closed || m->jump;
        if (made && !stop) {
            m->queue[m->queued++] = next;
            m->landed = true;
            frames++;
            WakeAllConditionVariable(&m->changed);
        } else if (made) give_back(m, &next.picture);
        ReleaseSRWLockExclusive(&m->lock);
        if (stop) return;
    }
    // Nothing at all from the start means it never will.
    if (frames == 0 && from == 0.0) {
        AcquireSRWLockExclusive(&m->lock);
        m->broken = true;
        WakeAllConditionVariable(&m->changed);
        while (!m->closed) SleepConditionVariableSRW(&m->changed, &m->lock, INFINITE, 0);
        ReleaseSRWLockExclusive(&m->lock);
    }
}

static void decode(void *context) {
    Decoder *d = context;
    Media *m = d->m;
    SetThreadDescription(GetCurrentThread(), L"livebeat video");
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    AcquireSRWLockExclusive(&m->lock);
    while (!m->closed) {
        const double repeat = floor(m->start / m->duration), from = m->start - repeat * m->duration;
        m->jump = false;
        ReleaseSRWLockExclusive(&m->lock);
        read_through(d, repeat, from);
        AcquireSRWLockExclusive(&m->lock);
        // On to the next repeat without a gap, unless somewhere else was asked for.
        if (!m->jump) m->start = (repeat + 1.0) * m->duration;
    }
    ReleaseSRWLockExclusive(&m->lock);
    RELEASE(d->reader);
    media_drop(m);
    free(d);
    CoUninitialize();
}

uint64_t viz_video_open(uint64_t owner, const uint8_t *path, size_t path_len) {
    if (path_len == 0) {
        viz_fail("no video chosen");
        return UINT64_MAX;
    }
    wchar_t *file = whole_path(path, path_len);
    if (!file) return UINT64_MAX;
    const DWORD is = GetFileAttributesW(file);
    if (is == INVALID_FILE_ATTRIBUTES || is & FILE_ATTRIBUTE_DIRECTORY) {
        viz_fail("there is no video at %.*s", (int)path_len, (const char *)path);
        free(file);
        return UINT64_MAX;
    }
    bool known;
    uint64_t slot = place_for(owner, file, &known);
    if (known || slot == UINT64_MAX) {
        free(file);
        return slot;
    }
    Decoder *d = calloc(1, sizeof *d);
    IMFAttributes *wishes = reader_wishes(false);
    PROPVARIANT length;
    PropVariantInit(&length);
    HRESULT hr = !win.device ? E_HANDLE : d && wishes ? MFCreateSourceReaderFromURL(file, wishes, &d->reader) : E_OUTOFMEMORY;
    // The sound is not for us to play.
    if (SUCCEEDED(hr)) hr = IMFSourceReader_SetStreamSelection(d->reader, MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (SUCCEEDED(hr)) hr = IMFSourceReader_SetStreamSelection(d->reader, VIDEO, TRUE);
    if (SUCCEEDED(hr)) hr = ask_for_bgra(d->reader);
    if (SUCCEEDED(hr)) hr = IMFSourceReader_GetPresentationAttribute(d->reader, MF_SOURCE_READER_MEDIASOURCE, &MF_PD_DURATION, &length);
    RELEASE(wishes);
    char *name = narrow(file_name(file));
    const double duration = SUCCEEDED(hr) ? (double)length.uhVal.QuadPart / 1e7 : 0.0;
    Media *m = NULL;
    if (hr == MF_E_TOPO_CODEC_NOT_FOUND || hr == MF_E_INVALIDMEDIATYPE) viz_fail("Windows cannot play the video in %s; it may need a codec from the Microsoft Store, or save it as H.264", name);
    else if (FAILED(hr)) viz_fail("Windows cannot play the video in %s: %s", name, what_failed(hr));
    else if (!(duration > 0.0) || !shape_of(d->reader, &d->shape)) viz_fail("%s has no picture", name);
    else if (!(m = media_new(owner, file))) no_place();
    free(name);
    if (m) {
        m->is_video = true;
        m->duration = duration;
        m->aspect = d->shape.aspect;
        d->m = media_hold(m);
        if (_beginthread(decode, 0, d) != (uintptr_t)-1) return give(slot, m);
        viz_fail("could not start decoding");
        media_drop(m);
        media_drop(m);
    } else free(file);
    if (d) RELEASE(d->reader);
    free(d);
    return UINT64_MAX;
}

void viz_video_want(uint64_t slot, double place) {
    Media *m = isfinite(place) && place >= 0.0 ? media_at(slot) : NULL;
    if (!m) return;
    AcquireSRWLockExclusive(&m->lock);
    while (m->is_video) {
        const double newest = m->queued ? m->queue[m->queued - 1].place : m->start;
        // Back in time, or so far ahead that decoding up to there would take longer than a jump.
        const bool behind = m->shown.view && place < m->shown_place - 0.05;
        // One jump ends before the next begins, and what it found is shown even if the place moved on since. Dragged or
        // played backwards, the picture would otherwise never change.
        if (!m->jump && (m->landed || !m->shown.view) && (behind || place > newest + 1.5)) {
            uint32_t used = 0;
            if (m->queued && floor(m->queue[0].place / m->duration) == floor(place / m->duration)) {
                give_back(m, &m->shown);
                m->shown = m->queue[used++].picture;
            }
            m->landed = false;
            for (uint32_t i = used; i < m->queued; i++) give_back(m, &m->queue[i].picture);
            m->queued = 0;
            m->start = place;
            m->jump = true;
            if (m->shown.view) m->shown_place = place;
        }
        uint32_t passed = 0;
        while (passed < m->queued && m->queue[passed].place <= place + 0.001) {
            give_back(m, &m->shown);
            m->shown = m->queue[passed].picture;
            m->shown_place = m->queue[passed++].place;
        }
        m->queued -= passed;
        memmove(m->queue, m->queue + passed, m->queued * sizeof *m->queue);
        if (passed || m->jump) WakeAllConditionVariable(&m->changed);
        // Started in the middle, the first picture there can be a little late.
        if (!m->shown.view && m->queued > 0 && !m->jump) {
            m->shown = m->queue[0].picture;
            m->shown_place = place;
            memmove(m->queue, m->queue + 1, --m->queued * sizeof *m->queue);
            WakeAllConditionVariable(&m->changed);
        }
        // The one after the right one is known to be too late, or the right one is not there yet.
        const bool ready = m->queued > 0 && m->shown.view && !m->jump;
        if (ready || m->broken || !win.is_preview) break;
        wait_for_change(m);
    }
    ReleaseSRWLockExclusive(&m->lock);
    media_drop(m);
}

// --- Folders ------------------------------------------------------------------------------

static int by_name(const void *a, const void *b) { return StrCmpLogicalW(*(wchar_t *const *)a, *(wchar_t *const *)b); }

static wchar_t **images_in(const wchar_t *folder, uint64_t *count) {
    const size_t len = wcslen(folder);
    wchar_t *pattern = malloc((len + 3) * sizeof *pattern), **files = NULL;
    *count = 0;
    if (!pattern) return NULL;
    swprintf(pattern, len + 3, L"%ls\\*", folder);
    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileExW(pattern, FindExInfoBasic, &found, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(pattern);
    uint64_t room = 0;
    if (search == INVALID_HANDLE_VALUE) return NULL;
    do {
        if (found.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_HIDDEN) || found.cFileName[0] == L'.' || !is_image_name(found.cFileName)) continue;
        if (*count == room) {
            wchar_t **more = realloc(files, (room = room ? room * 2 : 64) * sizeof *files);
            if (!more) break;
            files = more;
        }
        const size_t whole = len + wcslen(found.cFileName) + 2;
        wchar_t *file = malloc(whole * sizeof *file);
        if (!file) break;
        swprintf(file, whole, L"%ls\\%ls", folder, found.cFileName);
        files[(*count)++] = file;
    } while (FindNextFileW(search, &found));
    FindClose(search);
    if (files) qsort(files, *count, sizeof *files, by_name);
    return files;
}

uint64_t viz_folder_open(uint64_t owner, const uint8_t *path, size_t path_len) {
    if (path_len == 0) {
        viz_fail("no folder chosen");
        return UINT64_MAX;
    }
    wchar_t *folder = whole_path(path, path_len);
    if (!folder) return UINT64_MAX;
    const DWORD is = GetFileAttributesW(folder);
    uint64_t count = 0, slot = UINT64_MAX;
    wchar_t **files = NULL;
    bool known = false, same = false;
    if (is == INVALID_FILE_ATTRIBUTES || !(is & FILE_ATTRIBUTE_DIRECTORY)) viz_fail("there is no folder at %.*s", (int)path_len, (const char *)path);
    else if (!(files = images_in(folder, &count))) viz_fail("there are no pictures in %.*s", (int)path_len, (const char *)path);
    else slot = place_for(owner, folder, &known);
    // The same folder may have gained pictures since.
    if (known) {
        Media *before = media_at(slot);
        same = before && before->count == count;
        for (uint64_t i = 0; same && i < count; i++) same = wcscmp(before->files[i], files[i]) == 0;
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

typedef struct { Media *m; int at; } Loading;

static void CALLBACK load_one(PTP_CALLBACK_INSTANCE instance, void *context) {
    Loading *l = context;
    Media *m = l->m;
    Picture made;
    read_image(m->files[m->loaded[l->at].index], LARGEST_FOLDER_IMAGE, &made);
    AcquireSRWLockExclusive(&m->lock);
    m->loaded[l->at].picture = made; // without a view when it cannot be read, so it is not tried again
    m->loaded[l->at].state = READY;
    WakeAllConditionVariable(&m->changed);
    ReleaseSRWLockExclusive(&m->lock);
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
        *l = (Loading){media_hold(m), i};
        m->loaded[i] = (Loaded){.state = LOADING, .index = index};
        if (!TrySubmitThreadpoolCallback(load_one, l, NULL)) {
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
        AcquireSRWLockExclusive(&m->lock);
        now %= m->count;
        next %= m->count;
        for (int i = 0; i < LOADED; i++) {
            Loaded *l = &m->loaded[i];
            if (l->state != READY || l->index == now || l->index == next) continue;
            picture_free(&l->picture);
            l->state = EMPTY;
        }
        load_picture(m, now);
        load_picture(m, next);
        Loaded *l = find_loaded(m, now);
        while (win.is_preview && l && l->state != READY) wait_for_change(m);
        // Until it is loaded, and for one that cannot be read, the one before stays.
        if (l && l->state == READY && l->picture.view && l->picture.view != m->shown.view) {
            picture_free(&m->shown);
            m->shown = picture_ref(&l->picture);
            m->aspect = (float)l->picture.height / (float)l->picture.width;
        }
        ReleaseSRWLockExclusive(&m->lock);
    }
    media_drop(m);
}

// --- Cameras ------------------------------------------------------------------------------

// Asking Windows for its cameras takes a while, so a thread of its own does and keeps the names, one a line.
static SRWLOCK names_lock = SRWLOCK_INIT;
static char camera_names[4096];
static bool cameras_known;

static UINT32 find_cameras(IMFActivate ***all) {
    IMFAttributes *kind = NULL;
    UINT32 count = 0;
    *all = NULL;
    if (SUCCEEDED(MFCreateAttributes(&kind, 1)) && SUCCEEDED(IMFAttributes_SetGUID(kind, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, &MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID))) MFEnumDeviceSources(kind, all, &count);
    RELEASE(kind);
    return count;
}

static void let_cameras_go(IMFActivate **all, UINT32 count) {
    for (UINT32 i = 0; i < count; i++) IMFActivate_Release(all[i]);
    CoTaskMemFree(all);
}

static char *camera_name(IMFActivate *camera) {
    wchar_t *name = NULL;
    UINT32 len = 0;
    if (FAILED(IMFActivate_GetAllocatedString(camera, &MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &len))) return NULL;
    char *made = narrow(name);
    CoTaskMemFree(name);
    return made;
}

static void watch_cameras(void *unused) {
    SetThreadDescription(GetCurrentThread(), L"livebeat cameras");
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IMFAttributes *started = reader_wishes(true); // starts Media Foundation
    RELEASE(started);
    for (;; Sleep(2000)) {
        char names[sizeof camera_names] = {0};
        size_t used = 0;
        IMFActivate **all;
        const UINT32 count = find_cameras(&all);
        for (UINT32 i = 0; i < count; i++) {
            char *name = camera_name(all[i]);
            if (name && used + strlen(name) + 2 < sizeof names) used += (size_t)snprintf(names + used, sizeof names - used, "%s%s", used ? "\n" : "", name);
            free(name);
        }
        let_cameras_go(all, count);
        AcquireSRWLockExclusive(&names_lock);
        memcpy(camera_names, names, sizeof names);
        cameras_known = true;
        ReleaseSRWLockExclusive(&names_lock);
    }
}

// False until the first look around is done.
static bool cameras(char names[sizeof camera_names]) {
    static bool watched; // main thread only
    if (!watched) watched = _beginthread(watch_cameras, 0, NULL) != (uintptr_t)-1;
    AcquireSRWLockShared(&names_lock);
    memcpy(names, camera_names, sizeof camera_names);
    const bool known = cameras_known;
    ReleaseSRWLockShared(&names_lock);
    return known;
}

static bool has_line(const char *lines, const char *wanted) {
    const size_t len = strlen(wanted);
    for (const char *at = lines; at && *at; at = strchr(at, '\n') ? strchr(at, '\n') + 1 : NULL) {
        if (strncmp(at, wanted, len) == 0 && (at[len] == '\n' || at[len] == 0)) return true;
    }
    return false;
}

// The largest picture up to full HD that still moves smoothly.
static void pick_best(IMFSourceReader *reader) {
    IMFMediaType *best = NULL, *type = NULL;
    double most = 0.0;
    for (DWORD i = 0; SUCCEEDED(IMFSourceReader_GetNativeMediaType(reader, VIDEO, i, &type)); i++) {
        uint32_t w = 0, h = 0, frames = 0, seconds = 1;
        double worth = 0.0;
        if (pair_of(type, &MF_MT_FRAME_SIZE, &w, &h) && pair_of(type, &MF_MT_FRAME_RATE, &frames, &seconds)) {
            const double rate = (double)frames / seconds;
            worth = (double)w * h * (rate >= 24.0 ? 1.0 : 0.05) * (h > 1080 ? 0.01 : 1.0) * (1.0 + MIN(rate, 60.0) / 1000.0);
        }
        if (worth > most) {
            RELEASE(best);
            best = type;
            most = worth;
        } else IMFMediaType_Release(type);
    }
    IMFSourceReaderEx *more = NULL;
    DWORD flags = 0;
    if (best && SUCCEEDED(IMFSourceReader_QueryInterface(reader, &IID_IMFSourceReaderEx, (void **)&more))) IMFSourceReaderEx_SetNativeMediaType(more, VIDEO, best, &flags);
    RELEASE(more);
    RELEASE(best);
}

typedef struct { Media *m; uint32_t run; } Filming;

static void film(void *context) {
    Filming *f = context;
    Media *m = f->m;
    SetThreadDescription(GetCurrentThread(), L"livebeat camera");
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IMFAttributes *wishes = reader_wishes(true);
    IMFActivate **all;
    const UINT32 count = find_cameras(&all);
    IMFMediaSource *source = NULL;
    IMFSourceReader *reader = NULL;
    HRESULT hr = MF_E_NOT_FOUND;
    for (UINT32 i = 0; i < count && !source; i++) {
        char *name = camera_name(all[i]);
        if (name && strcmp(name, m->wanted) == 0) hr = IMFActivate_ActivateObject(all[i], &IID_IMFMediaSource, (void **)&source);
        free(name);
    }
    let_cameras_go(all, count);
    Shape shape;
    if (SUCCEEDED(hr)) hr = MFCreateSourceReaderFromMediaSource(source, wishes, &reader);
    if (SUCCEEDED(hr)) pick_best(reader);
    if (SUCCEEDED(hr)) hr = ask_for_bgra(reader);
    if (SUCCEEDED(hr) && !shape_of(reader, &shape)) hr = MF_E_INVALIDMEDIATYPE;
    bool wanted = true;
    while (SUCCEEDED(hr) && wanted) {
        DWORD flags = 0;
        IMFSample *sample = NULL;
        Picture made = {0};
        hr = IMFSourceReader_ReadSample(reader, VIDEO, 0, NULL, &flags, NULL, &sample);
        if (SUCCEEDED(hr) && flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM)) hr = MF_E_VIDEO_RECORDING_DEVICE_INVALIDATED;
        if (SUCCEEDED(hr) && flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) shape_of(reader, &shape);
        if (SUCCEEDED(hr) && sample) to_picture(m, sample, &shape, &made);
        RELEASE(sample);
        AcquireSRWLockExclusive(&m->lock);
        wanted = !m->closed && m->run == f->run;
        if (made.view && wanted) {
            give_back(m, &m->shown);
            m->shown = made;
            m->aspect = shape.aspect;
        } else picture_free(&made);
        ReleaseSRWLockExclusive(&m->lock);
    }
    AcquireSRWLockExclusive(&m->lock);
    if (m->run == f->run) {
        m->running = false;
        // Tried again in a second; until it works this is what is wrong.
        if (hr == E_ACCESSDENIED) snprintf(m->problem, sizeof m->problem, "Windows does not allow the camera; change that in Settings under Privacy & security, Camera");
        else if (hr == MF_E_VIDEO_RECORDING_DEVICE_PREEMPTED || hr == MF_E_HW_MFT_FAILED_START_STREAMING) snprintf(m->problem, sizeof m->problem, "%s gives no picture; another app may hold it", m->wanted);
        else snprintf(m->problem, sizeof m->problem, "%s does not work: %s", m->wanted, what_failed(hr));
        picture_free(&m->shown);
    }
    ReleaseSRWLockExclusive(&m->lock);
    RELEASE(reader);
    if (source) IMFMediaSource_Shutdown(source);
    RELEASE(source);
    RELEASE(wishes);
    media_drop(m);
    free(f);
    CoUninitialize();
}

static void stop_live(Media *m) {
    ndi_shut(m->ndi); // first, as it shows pictures until then, and takes both locks for that
    m->ndi = NULL;
    EnterCriticalSection(&win.context_lock);
    AcquireSRWLockExclusive(&m->lock);
    SpoutEnd *receiver = m->receiver;
    m->receiver = NULL;
    m->run++;
    m->running = false;
    m->problem[0] = 0;
    picture_free(&m->shown);
    ReleaseSRWLockExclusive(&m->lock);
    picture_free(&m->received);
    spout_receiver_close(receiver);
    LeaveCriticalSection(&win.context_lock);
}

// Both say what is wrong, or nothing.
static void tend_camera(Media *m, char *why, size_t cap) {
    char names[sizeof camera_names];
    why[0] = 0;
    if (!cameras(names)) return;
    if (!has_line(names, m->wanted)) {
        stop_live(m);
        snprintf(why, cap, "%s is not connected", m->wanted);
        return;
    }
    AcquireSRWLockExclusive(&m->lock);
    snprintf(why, cap, "%s", m->running ? "" : m->problem);
    const bool start = !m->running, silent = !m->shown.view;
    if (start) {
        m->running = true;
        m->run++;
        m->since = seconds_now();
    } else if (silent && seconds_now() - m->since > 4.0) snprintf(why, cap, "%s gives no picture; another app may hold it", m->wanted);
    const uint32_t run = m->run;
    ReleaseSRWLockExclusive(&m->lock);
    if (!start) return;
    Filming *f = malloc(sizeof *f);
    if (f) *f = (Filming){media_hold(m), run};
    if (f && _beginthread(film, 0, f) != (uintptr_t)-1) return;
    if (f) media_drop(m);
    free(f);
    AcquireSRWLockExclusive(&m->lock);
    m->running = false;
    ReleaseSRWLockExclusive(&m->lock);
}

// --- Spout --------------------------------------------------------------------------------

static void tend_spout(Media *m, char *why, size_t cap) {
    why[0] = 0;
    const bool there = spout_is_sending(m->wanted);
    if (!there) {
        if (m->receiver) stop_live(m);
        snprintf(why, cap, "%s is not sending Spout now", m->wanted);
    } else if (!m->receiver) {
        EnterCriticalSection(&win.context_lock);
        m->receiver = spout_receiver(win.device, m->wanted);
        LeaveCriticalSection(&win.context_lock);
    }
}

// What others send is sRGB, but only a copy without a fixed kind can be read as that.
static bool as_srgb(DXGI_FORMAT sent, DXGI_FORMAT *stored, DXGI_FORMAT *read) {
    switch (sent) {
        case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            *stored = DXGI_FORMAT_B8G8R8A8_TYPELESS, *read = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
            return true;
        case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: case DXGI_FORMAT_B8G8R8X8_TYPELESS:
            *stored = DXGI_FORMAT_B8G8R8X8_TYPELESS, *read = DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
            return true;
        case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: case DXGI_FORMAT_R8G8B8A8_TYPELESS:
            *stored = DXGI_FORMAT_R8G8B8A8_TYPELESS, *read = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            return true;
        default: return false;
    }
}

static void receive(Media *m) {
    int fresh = 0;
    ID3D11Texture2D *sent = spout_receive(m->receiver, &fresh);
    if (!sent || (!fresh && m->received.view)) return;
    D3D11_TEXTURE2D_DESC is;
    DXGI_FORMAT stored, read;
    ID3D11Texture2D_GetDesc(sent, &is);
    bool changed = false;
    if (as_srgb(is.Format, &stored, &read)) {
        D3D11_TEXTURE2D_DESC had = {0};
        if (m->received.texture) ID3D11Texture2D_GetDesc(m->received.texture, &had);
        if (had.Width != is.Width || had.Height != is.Height || had.Format != stored) {
            picture_free(&m->received);
            if (!spare_picture(m, is.Width, is.Height, stored, read, &m->received)) return;
            changed = true;
        }
        ID3D11DeviceContext_CopyResource(win.context, (ID3D11Resource *)m->received.texture, (ID3D11Resource *)sent);
    } else if (m->received.texture != sent) { // more than 8 bits a colour, which are light already
        picture_free(&m->received);
        if (!picture_view(&m->received, sent, is.Format)) return;
        changed = true;
    }
    if (!changed) return;
    AcquireSRWLockExclusive(&m->lock);
    picture_free(&m->shown);
    m->shown = picture_ref(&m->received);
    m->aspect = (float)is.Height / (float)is.Width;
    ReleaseSRWLockExclusive(&m->lock);
}

void media_receive(void) {
    for (uint64_t i = 0; i < VIZ_MEDIA; i++) {
        Media *m = media_at(i + VIZ_IMAGES);
        if (m && m->receiver) receive(m);
        media_drop(m);
    }
}

// --- NDI ----------------------------------------------------------------------------------

// On NDI's thread.
static void got_ndi(void *context, const NdiPicture *p) {
    Media *m = context;
    const size_t stride = (size_t)p->width * 4, size = stride * p->height;
    if (m->room < size) {
        free(m->pixels);
        m->pixels = malloc(size);
        m->room = m->pixels ? size : 0;
    }
    Picture made;
    if (!m->pixels || !spare_picture(m, p->width, p->height, DXGI_FORMAT_B8G8R8A8_TYPELESS, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, &made)) return;
    ndi_copy(p, m->pixels, stride);
    EnterCriticalSection(&win.context_lock);
    ID3D11DeviceContext_UpdateSubresource(win.context, (ID3D11Resource *)made.texture, 0, NULL, m->pixels, (UINT)stride, 0);
    LeaveCriticalSection(&win.context_lock);
    AcquireSRWLockExclusive(&m->lock);
    give_back(m, &m->shown);
    m->shown = made;
    m->aspect = p->aspect;
    ReleaseSRWLockExclusive(&m->lock);
}

static void tend_ndi(Media *m, char *why, size_t cap) {
    why[0] = 0;
    if (!m->ndi) {
        const char *missing = ndi_missing();
        if (!missing && !(m->ndi = ndi_open(m->wanted, got_ndi, m))) missing = "NDI does not start";
        if (missing) snprintf(why, cap, "%s", missing);
    } else if (!ndi_is_there(m->ndi)) {
        AcquireSRWLockExclusive(&m->lock);
        picture_free(&m->shown);
        ReleaseSRWLockExclusive(&m->lock);
        snprintf(why, cap, "%s is not sending NDI now", m->wanted);
    }
}

// --- Live input ---------------------------------------------------------------------------

// Says what is wrong, or nothing.
static void tend(Media *m, char *why, size_t cap) { (m->kind == VIZ_LIVE_CAMERA ? tend_camera : m->kind == VIZ_LIVE_NDI ? tend_ndi : tend_spout)(m, why, cap); }

// A made-up face in front of a wall, for previews: they never touch the real thing.
static bool stand_in(Picture *p) {
    enum { W = 640, H = 360 };
    uint8_t *pixels = malloc(W * H * 4), *to = pixels;
    if (!pixels) return false;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++, to += 4) {
            float dx = (x - W / 2) / 62.0f, head = dx * dx + (y - 140) / 82.0f * ((y - 140) / 82.0f);
            float sx = (x - W / 2) / 170.0f, body = sx * sx + (y - H) / 130.0f * ((y - H) / 130.0f);
            float shade = 0.75f + 0.25f * (float)(W - x) / W;
            float r = 40, g = 44, b = 60;
            if (body < 1.0f) r = 70, g = 60, b = 130;
            if (head < 1.0f) r = 225, g = 170, b = 140;
            to[0] = (uint8_t)(b * shade), to[1] = (uint8_t)(g * shade), to[2] = (uint8_t)(r * shade), to[3] = 255;
        }
    }
    const bool ok = picture_make(p, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, W, H, FOR_SHADERS, pixels, W * 4);
    free(pixels);
    return ok;
}

uint64_t viz_live_open(uint32_t kind, const uint8_t *name, size_t name_len) {
    if (name_len == 0) {
        viz_fail(kind == VIZ_LIVE_CAMERA ? "no camera chosen" : "no source chosen");
        return UINT64_MAX;
    }
    wchar_t *path = wide(name, name_len);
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
    if (!m || !(m->wanted = narrow(path))) {
        if (m) media_drop(m);
        else free(path);
        no_place();
        return UINT64_MAX;
    }
    m->kind = kind;
    if (win.is_preview) {
        stand_in(&m->shown);
        m->aspect = 360.0f / 640.0f;
    } else tend(m, why, sizeof why);
    return give(slot, m);
}

uint64_t viz_live_tend(uint64_t slot, uint8_t *out, size_t cap) {
    Media *m = media_at(slot);
    char why[256] = {0};
    if (m && m->wanted && !win.is_preview) tend(m, why, sizeof why);
    media_drop(m);
    return give_text(why, out, cap);
}

uint64_t viz_live_names(uint32_t kind, uint8_t *out, size_t cap) {
    char names[8192] = {0};
    if (kind == VIZ_LIVE_NDI) {
        ndi_names(names, sizeof names);
        return give_text(names, out, cap);
    }
    if (kind == VIZ_LIVE_CAMERA) {
        cameras(names);
        return give_text(names, out, cap);
    }
    // Everything there is to receive but this app's own output, which would only show itself.
    const size_t len = MIN(spout_names(names, sizeof names - 1), sizeof names - 1);
    names[len] = 0;
    char others[sizeof names] = {0};
    size_t used = 0;
    for (char *rest = names, *line; (line = strtok_s(rest, "\n", &rest));) {
        if (strcmp(line, output_name()) != 0) used += (size_t)snprintf(others + used, sizeof others - used, "%s%s", used ? "\n" : "", line);
    }
    return give_text(others, out, cap);
}

// --- All of them --------------------------------------------------------------------------

void viz_media_info(uint64_t slot, float *out, size_t cap) {
    if (cap < 4) return;
    memset(out, 0, 4 * sizeof *out);
    Media *m = media_at(slot);
    if (!m) return;
    AcquireSRWLockShared(&m->lock);
    out[0] = m->shown.view ? m->aspect : 0.0f; // out[1] stays 0: everything comes upright
    out[2] = (float)m->duration;
    out[3] = (float)m->count;
    ReleaseSRWLockShared(&m->lock);
    media_drop(m);
}

void viz_media_keep(uint64_t slots) {
    for (int i = 0; i < VIZ_MEDIA; i++) {
        if (slots >> (i + VIZ_IMAGES) & 1) continue;
        AcquireSRWLockExclusive(&media_lock);
        Media *m = media[i];
        media[i] = NULL;
        ReleaseSRWLockExclusive(&media_lock);
        if (!m) continue;
        AcquireSRWLockExclusive(&m->lock);
        m->closed = true;
        WakeAllConditionVariable(&m->changed);
        ReleaseSRWLockExclusive(&m->lock);
        if (m->wanted) stop_live(m);
        media_drop(m);
    }
}

bool media_picture(int index, Picture *held) {
    Media *m = media_at((uint64_t)index + VIZ_IMAGES);
    if (!m) return false;
    AcquireSRWLockShared(&m->lock);
    *held = picture_ref(&m->shown);
    ReleaseSRWLockShared(&m->lock);
    media_drop(m);
    return held->view;
}
