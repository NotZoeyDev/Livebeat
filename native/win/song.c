// Reads audio files with Media Foundation, and plays through whatever output Windows uses now. For ../sound.c.
#include "../sound.h"
#include "win.h"

#include <audioclient.h>
#include <avrt.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <process.h>
#include <stdatomic.h>

// These are in no library.
static const GUID I_CLIENT = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
static const GUID I_RENDER = {0xF294ACFC, 0x3146, 0x4483, {0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2}};

enum { SOUND = (int)MF_SOURCE_READER_FIRST_AUDIO_STREAM };

struct Song {
    IMFSourceReader *reader;
    double rate;
    uint32_t channels;
    bool here, started; // this thread took part in COM and Media Foundation
    bool drained;
    float *left_over; // samples decoded that nobody took yet
    size_t have, at, room; // in frames
    double skip_to; // a seek can land before the second wanted; less than 0 when it is there
};

void song_close(Song *s) {
    RELEASE(s->reader);
    if (s->started) MFShutdown();
    if (s->here) CoUninitialize();
    free(s->left_over);
    free(s);
}

Song *song_open(const uint8_t *path, size_t len, SongShape *shape) {
    wchar_t *file = whole_path(path, len);
    if (!file) return NULL;
    const DWORD is = GetFileAttributesW(file);
    if (is == INVALID_FILE_ATTRIBUTES || is & FILE_ATTRIBUTE_DIRECTORY) {
        viz_fail("there is no audio file at %.*s", (int)len, (const char *)path);
        free(file);
        return NULL;
    }
    Song *s = calloc(1, sizeof *s);
    IMFMediaType *wanted = NULL, *made = NULL;
    PROPVARIANT length;
    PropVariantInit(&length);
    HRESULT hr = s ? S_OK : E_OUTOFMEMORY;
    if (s) s->here = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
    if (SUCCEEDED(hr)) hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (s && SUCCEEDED(hr)) s->started = true;
    if (SUCCEEDED(hr)) hr = MFCreateSourceReaderFromURL(file, NULL, &s->reader);
    if (SUCCEEDED(hr)) hr = IMFSourceReader_SetStreamSelection(s->reader, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (SUCCEEDED(hr)) hr = IMFSourceReader_SetStreamSelection(s->reader, (DWORD)SOUND, TRUE);
    if (SUCCEEDED(hr)) hr = MFCreateMediaType(&wanted);
    if (SUCCEEDED(hr)) hr = IMFMediaType_SetGUID(wanted, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    if (SUCCEEDED(hr)) hr = IMFMediaType_SetGUID(wanted, &MF_MT_SUBTYPE, &MFAudioFormat_Float);
    if (SUCCEEDED(hr)) hr = IMFSourceReader_SetCurrentMediaType(s->reader, (DWORD)SOUND, NULL, wanted);
    if (SUCCEEDED(hr)) hr = IMFSourceReader_GetCurrentMediaType(s->reader, (DWORD)SOUND, &made);
    UINT32 rate = 0, channels = 0;
    if (SUCCEEDED(hr)) hr = IMFMediaType_GetUINT32(made, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    if (SUCCEEDED(hr)) hr = IMFMediaType_GetUINT32(made, &MF_MT_AUDIO_NUM_CHANNELS, &channels);
    if (SUCCEEDED(hr) && (rate == 0 || channels == 0 || channels > MOST_CHANNELS)) hr = MF_E_INVALIDMEDIATYPE;
    if (SUCCEEDED(hr)) hr = IMFSourceReader_GetPresentationAttribute(s->reader, (DWORD)MF_SOURCE_READER_MEDIASOURCE, &MF_PD_DURATION, &length);
    if (SUCCEEDED(hr) && length.uhVal.QuadPart == 0) hr = MF_E_INVALIDMEDIATYPE;
    if (SUCCEEDED(hr)) {
        s->rate = rate;
        s->channels = channels;
        s->skip_to = -1.0;
        *shape = (SongShape){.rate = rate, .seconds = (double)length.uhVal.QuadPart / 1e7, .channels = channels};
    } else {
        char *name = narrow(file_name(file));
        if (hr == MF_E_INVALIDSTREAMNUMBER) viz_fail("%s has no sound", name);
        else if (hr == MF_E_TOPO_CODEC_NOT_FOUND || hr == MF_E_INVALIDMEDIATYPE || hr == MF_E_UNSUPPORTED_BYTESTREAM_TYPE) viz_fail("Windows cannot play %s; save it as MP3, M4A, WAV or FLAC", name);
        else viz_fail("Windows cannot play %s: %s", name, what_failed(hr));
        free(name);
        if (s) song_close(s);
        s = NULL;
    }
    PropVariantClear(&length);
    RELEASE(wanted);
    RELEASE(made);
    free(file);
    return s;
}

// Decodes on until there are samples left over. False at the end.
static bool decode_more(Song *s) {
    while (!s->drained) {
        DWORD flags = 0;
        LONGLONG begins = 0;
        IMFSample *sample = NULL;
        IMFMediaBuffer *buffer = NULL;
        BYTE *data = NULL;
        DWORD size = 0;
        HRESULT hr = IMFSourceReader_ReadSample(s->reader, (DWORD)SOUND, 0, NULL, &flags, &begins, &sample);
        if (FAILED(hr) || flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR)) s->drained = true;
        s->have = s->at = 0;
        if (SUCCEEDED(hr) && sample) hr = IMFSample_ConvertToContiguousBuffer(sample, &buffer);
        if (SUCCEEDED(hr) && buffer && SUCCEEDED(IMFMediaBuffer_Lock(buffer, &data, NULL, &size))) {
            const size_t frames = size / (s->channels * sizeof(float));
            if (frames > s->room) {
                float *more = realloc(s->left_over, frames * s->channels * sizeof *more);
                if (more) {
                    s->left_over = more;
                    s->room = frames;
                }
            }
            if (frames <= s->room) {
                memcpy(s->left_over, data, frames * s->channels * sizeof(float));
                s->have = frames;
            }
            IMFMediaBuffer_Unlock(buffer);
        }
        RELEASE(buffer);
        RELEASE(sample);
        if (s->skip_to >= 0.0 && s->have > 0) {
            const double early = (s->skip_to - (double)begins / 1e7) * s->rate;
            if (early >= (double)s->have) s->have = 0;
            else {
                if (early > 0.0) s->at = (size_t)early;
                s->skip_to = -1.0;
            }
        }
        if (s->have > s->at) return true;
    }
    return false;
}

size_t song_read(Song *s, float *samples, size_t frames) {
    size_t done = 0;
    while (done < frames) {
        if (s->at == s->have && !decode_more(s)) break;
        const size_t count = MIN(frames - done, s->have - s->at);
        memcpy(samples + done * s->channels, s->left_over + s->at * s->channels, count * s->channels * sizeof *samples);
        s->at += count;
        done += count;
    }
    return done;
}

bool song_seek(Song *s, double second) {
    PROPVARIANT to;
    PropVariantInit(&to);
    to.vt = VT_I8;
    to.hVal.QuadPart = (LONGLONG)(second * 1e7);
    if (FAILED(IMFSourceReader_SetCurrentPosition(s->reader, &GUID_NULL, &to))) return false;
    s->drained = false;
    s->have = s->at = 0;
    s->skip_to = second;
    return true;
}

// --- The speakers -------------------------------------------------------------------------

typedef struct {
    IMMDevice *device;
    IAudioClient *client;
    IAudioRenderClient *render;
    HANDLE wanted, stop, thread;
    UINT32 room;
    uint32_t rate;
    char name[256]; // empty: whatever output is in use
} Speaker;
static Speaker *speaker; // the window's thread changes it
static _Atomic double delay = -1.0;

static void close_output(Speaker *s) {
    if (s->client) IAudioClient_Stop(s->client);
    RELEASE(s->render);
    RELEASE(s->client);
    RELEASE(s->device);
}

static HRESULT open_output(Speaker *s) {
    s->device = output_called(s->name);
    HRESULT hr = s->device ? S_OK : E_FAIL;
    if (SUCCEEDED(hr)) hr = IMMDevice_Activate(s->device, &I_CLIENT, CLSCTX_ALL, NULL, (void **)&s->client);
    const WAVEFORMATEX format = {WAVE_FORMAT_IEEE_FLOAT, 2, s->rate, s->rate * 8, 8, 32, 0};
    if (SUCCEEDED(hr)) hr = IAudioClient_Initialize(s->client, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 400000, 0, &format, NULL); // 40 ms
    if (SUCCEEDED(hr)) hr = IAudioClient_SetEventHandle(s->client, s->wanted);
    if (SUCCEEDED(hr)) hr = IAudioClient_GetBufferSize(s->client, &s->room);
    if (SUCCEEDED(hr)) hr = IAudioClient_GetService(s->client, &I_RENDER, (void **)&s->render);
    if (SUCCEEDED(hr)) hr = IAudioClient_Start(s->client);
    REFERENCE_TIME late = 0;
    if (SUCCEEDED(hr) && SUCCEEDED(IAudioClient_GetStreamLatency(s->client, &late))) atomic_store(&delay, (double)late / 1e7 + (double)s->room / s->rate);
    if (FAILED(hr)) close_output(s);
    return hr;
}

// Whether the user has changed over to another output since.
static bool plays_elsewhere(Speaker *s) {
    if (s->name[0]) return false;
    IMMDevice *now = output_called("");
    wchar_t *was = NULL, *is = NULL;
    const bool moved = now && s->device && SUCCEEDED(IMMDevice_GetId(now, &is)) && SUCCEEDED(IMMDevice_GetId(s->device, &was)) && wcscmp(was, is) != 0;
    CoTaskMemFree(was);
    CoTaskMemFree(is);
    RELEASE(now);
    return moved;
}

static unsigned __stdcall speak(void *context) {
    Speaker *s = context;
    SetThreadDescription(GetCurrentThread(), L"livebeat song");
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    DWORD task = 0;
    HANDLE kept = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    const HANDLE both[2] = {s->stop, s->wanted};
    double looked = seconds_now();
    HRESULT hr = open_output(s);
    while (WaitForMultipleObjects(2, both, FALSE, 200) != WAIT_OBJECT_0) {
        UINT32 waiting = 0;
        BYTE *data = NULL;
        if (s->render && SUCCEEDED(hr = IAudioClient_GetCurrentPadding(s->client, &waiting)) && waiting < s->room && SUCCEEDED(hr = IAudioRenderClient_GetBuffer(s->render, s->room - waiting, &data))) {
            speaker_fill((float *)data, s->room - waiting);
            hr = IAudioRenderClient_ReleaseBuffer(s->render, s->room - waiting, 0);
        }
        if (seconds_now() - looked < 1.0) continue;
        looked = seconds_now();
        // Unplugged, or another output plays now.
        if (FAILED(hr) || !s->render || plays_elsewhere(s)) {
            close_output(s);
            hr = open_output(s);
        }
    }
    close_output(s);
    if (kept) AvRevertMmThreadCharacteristics(kept);
    CoUninitialize();
    return 0;
}

bool speaker_lost(void) { return false; } // its thread looks for it again by itself

bool speaker_loops(const char *name) {
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IMMDevice *out = output_called(name);
    wchar_t *id = NULL;
    const bool loops = out && SUCCEEDED(IMMDevice_GetId(out, &id)) && heard_is(id);
    CoTaskMemFree(id);
    RELEASE(out);
    CoUninitialize();
    if (loops) viz_fail("Livebeat would hear itself, as its input is what this PC plays; pick another input or output");
    return loops;
}

bool speaker_open(double rate, const char *name) {
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IMMDevice *there = output_called(name);
    const bool found = there != NULL;
    RELEASE(there);
    CoUninitialize();
    if (!found) {
        if (*name) viz_fail("there is no output called \"%s\" now", name);
        else viz_fail("this PC has no output to play through");
        return false;
    }
    Speaker *s = calloc(1, sizeof *s);
    if (s) {
        s->rate = (uint32_t)rate;
        strncpy_s(s->name, sizeof s->name, name, _TRUNCATE);
        s->wanted = CreateEventW(NULL, FALSE, FALSE, NULL);
        s->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
        s->thread = (HANDLE)_beginthreadex(NULL, 0, speak, s, 0, NULL);
    }
    if (!s || !s->thread) {
        viz_fail("could not start playing");
        free(s);
        return false;
    }
    speaker = s;
    return true;
}

void speaker_close(void) {
    if (!speaker) return;
    SetEvent(speaker->stop);
    WaitForSingleObject(speaker->thread, INFINITE);
    CloseHandle(speaker->thread);
    CloseHandle(speaker->wanted);
    CloseHandle(speaker->stop);
    free(speaker);
    speaker = NULL;
    atomic_store(&delay, -1.0);
}

double speaker_delay(void) { return atomic_load(&delay); }
