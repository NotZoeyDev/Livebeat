// Live input: one device mixed down to mono for ../sound.c. Besides microphones and line inputs, Windows
// can listen to what an output plays, so no virtual cable is needed. The twin of ../mac/audio.m.
#include "../sound.h"
#include "win.h"

#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <process.h>
#include <stdatomic.h>
#include <stdio.h>

// These are in no library.
static const GUID DEVICES = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const GUID I_DEVICES = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const GUID I_CLIENT = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
static const GUID I_CAPTURE = {0xC8ADBD64, 0xE71E, 0x48A0, {0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17}};
static const PROPERTYKEY FRIENDLY_NAME = {{0xA45C254E, 0xDF1C, 0x4EFD, {0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0}}, 14};
static const GUID FLOAT_SAMPLES = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};

enum { MAX_DEVICES = 64, NAME = 256 };
// Whatever the PC plays right now, also when the user changes over to headphones. The first one in the list, and
// the start of `Settings.input` in settings.blood.
static const char ALL_IT_PLAYS[] = "What this PC plays";
static const char AN_OUTPUT[] = " (what it plays)";


typedef struct { char name[NAME]; wchar_t *id; bool is_output; } Input; // no id: the output in use now

typedef struct {
    IMMDevice *device;
    IAudioClient *client;
    IAudioCaptureClient *capture;
    HANDLE filled, stop, thread;
    Input input;
    uint32_t channels;
    float rate;
} Listening;
static Listening *listening; // main thread only

static IMMDeviceEnumerator *enumerator(void) {
    IMMDeviceEnumerator *all = NULL;
    CoCreateInstance(&DEVICES, NULL, CLSCTX_ALL, &I_DEVICES, (void **)&all);
    return all;
}

static void name_of(IMMDevice *device, char name[NAME]) {
    IPropertyStore *about = NULL;
    PROPVARIANT value;
    PropVariantInit(&value);
    name[0] = 0;
    if (SUCCEEDED(IMMDevice_OpenPropertyStore(device, STGM_READ, &about)) && SUCCEEDED(IPropertyStore_GetValue(about, &FRIENDLY_NAME, &value)) && value.vt == VT_LPWSTR) {
        if (!WideCharToMultiByte(CP_UTF8, 0, value.pwszVal, -1, name, NAME - (int)sizeof AN_OUTPUT, NULL, NULL)) name[0] = 0;
    }
    PropVariantClear(&value);
    RELEASE(about);
}

static uint32_t list_inputs(Input inputs[MAX_DEVICES]) {
    uint32_t count = 0;
    inputs[count++] = (Input){.is_output = true};
    strcpy_s(inputs[0].name, NAME, ALL_IT_PLAYS);
    IMMDeviceEnumerator *all = enumerator();
    for (int outputs = 0; all && outputs < 2; outputs++) {
        IMMDeviceCollection *some = NULL;
        UINT there = 0;
        if (SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(all, outputs ? eRender : eCapture, DEVICE_STATE_ACTIVE, &some))) IMMDeviceCollection_GetCount(some, &there);
        for (UINT i = 0; i < there && count < MAX_DEVICES; i++) {
            IMMDevice *device = NULL;
            if (FAILED(IMMDeviceCollection_Item(some, i, &device))) continue;
            Input *input = &inputs[count];
            *input = (Input){.is_output = outputs};
            name_of(device, input->name);
            if (outputs) strcat_s(input->name, NAME, AN_OUTPUT);
            if (SUCCEEDED(IMMDevice_GetId(device, &input->id))) count++;
            RELEASE(device);
        }
        RELEASE(some);
    }
    RELEASE(all);
    return count;
}

static void let_inputs_go(Input *inputs, uint32_t count) { for (uint32_t i = 0; i < count; i++) CoTaskMemFree(inputs[i].id); }

bool heard_is(const wchar_t *id) { return listening && listening->input.is_output && (!listening->input.id || wcscmp(listening->input.id, id) == 0); }

IMMDevice *output_called(const char *name) {
    IMMDeviceEnumerator *all = enumerator();
    IMMDeviceCollection *some = NULL;
    IMMDevice *found = NULL;
    UINT there = 0;
    if (all && !*name) IMMDeviceEnumerator_GetDefaultAudioEndpoint(all, eRender, eConsole, &found);
    else if (all && SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(all, eRender, DEVICE_STATE_ACTIVE, &some))) IMMDeviceCollection_GetCount(some, &there);
    for (UINT i = 0; i < there && !found; i++) {
        char title[NAME];
        if (FAILED(IMMDeviceCollection_Item(some, i, &found))) continue;
        name_of(found, title);
        if (strcmp(title, name) != 0) RELEASE(found);
    }
    RELEASE(some);
    RELEASE(all);
    return found;
}

uint64_t viz_audio_outputs(uint8_t *out, size_t cap) {
    size_t used = 0;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IMMDeviceEnumerator *all = enumerator();
    IMMDeviceCollection *some = NULL;
    UINT there = 0;
    if (all && SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(all, eRender, DEVICE_STATE_ACTIVE, &some))) IMMDeviceCollection_GetCount(some, &there);
    for (UINT i = 0; i < there; i++) {
        IMMDevice *device = NULL;
        char title[NAME];
        if (FAILED(IMMDeviceCollection_Item(some, i, &device))) continue;
        name_of(device, title);
        RELEASE(device);
        const size_t len = strlen(title);
        if (!len || used + len + 1 > cap) continue;
        if (used) out[used++] = '\n';
        memcpy(out + used, title, len);
        used += len;
    }
    RELEASE(some);
    RELEASE(all);
    CoUninitialize();
    return used;
}

static size_t join_names(const Input *inputs, uint32_t count, const char *between, char *out, size_t cap) {
    size_t used = 0;
    out[0] = 0;
    for (uint32_t i = 0; i < count && used < cap; i++) used += (size_t)snprintf(out + used, cap - used, "%s%s", i ? between : "", inputs[i].name);
    return MIN(used, cap - 1);
}

uint64_t viz_audio_inputs(uint8_t *out, size_t cap) {
    Input inputs[MAX_DEVICES];
    char names[MAX_DEVICES * 64];
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    const uint32_t count = list_inputs(inputs);
    join_names(inputs, count, "\n", names, sizeof names);
    let_inputs_go(inputs, count);
    CoUninitialize();
    return give_text(names, out, cap);
}

// Shares the device with everyone else, in floats whatever it runs in.
static HRESULT open_device(Listening *l) {
    IMMDeviceEnumerator *all = enumerator();
    WAVEFORMATEX *mix = NULL;
    HRESULT hr = all ? S_OK : E_FAIL;
    if (SUCCEEDED(hr)) hr = l->input.id ? IMMDeviceEnumerator_GetDevice(all, l->input.id, &l->device) : IMMDeviceEnumerator_GetDefaultAudioEndpoint(all, eRender, eConsole, &l->device);
    RELEASE(all);
    if (SUCCEEDED(hr)) hr = IMMDevice_Activate(l->device, &I_CLIENT, CLSCTX_ALL, NULL, (void **)&l->client);
    if (SUCCEEDED(hr)) hr = IAudioClient_GetMixFormat(l->client, &mix);
    if (SUCCEEDED(hr)) {
        l->channels = mix->nChannels;
        l->rate = (float)mix->nSamplesPerSec;
        const WORD frame = (WORD)(mix->nChannels * sizeof(float));
        WAVEFORMATEXTENSIBLE wanted = {
            .Format = {WAVE_FORMAT_EXTENSIBLE, mix->nChannels, mix->nSamplesPerSec, mix->nSamplesPerSec * frame, frame, 32, sizeof wanted - sizeof wanted.Format},
            .Samples.wValidBitsPerSample = 32, .SubFormat = FLOAT_SAMPLES,
            .dwChannelMask = mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE ? ((WAVEFORMATEXTENSIBLE *)mix)->dwChannelMask : 0,
        };
        const DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY | (l->input.is_output ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0);
        hr = IAudioClient_Initialize(l->client, AUDCLNT_SHAREMODE_SHARED, flags, 200000, 0, &wanted.Format, NULL); // 20 ms
    }
    CoTaskMemFree(mix);
    if (SUCCEEDED(hr)) hr = IAudioClient_SetEventHandle(l->client, l->filled);
    if (SUCCEEDED(hr)) hr = IAudioClient_GetService(l->client, &I_CAPTURE, (void **)&l->capture);
    if (SUCCEEDED(hr)) hr = IAudioClient_Start(l->client);
    return hr;
}

static void close_device(Listening *l) {
    if (l->client) IAudioClient_Stop(l->client);
    RELEASE(l->capture);
    RELEASE(l->client);
    RELEASE(l->device);
}

static HRESULT hear(Listening *l) {
    UINT32 waiting = 0;
    HRESULT hr;
    while (SUCCEEDED(hr = IAudioCaptureClient_GetNextPacketSize(l->capture, &waiting)) && waiting > 0) {
        BYTE *data = NULL;
        UINT32 frames = 0;
        DWORD flags = 0;
        hr = IAudioCaptureClient_GetBuffer(l->capture, &data, &frames, &flags, NULL, NULL);
        if (FAILED(hr)) return hr;
        heard_put(flags & AUDCLNT_BUFFERFLAGS_SILENT ? NULL : (const float *)data, l->channels, frames);
        IAudioCaptureClient_ReleaseBuffer(l->capture, frames);
    }
    return hr;
}

// Whether the user has changed over to another output since.
static bool plays_elsewhere(Listening *l) {
    if (l->input.id || !l->device) return false;
    IMMDeviceEnumerator *all = enumerator();
    IMMDevice *now = NULL;
    wchar_t *was = NULL, *is = NULL;
    bool moved = all && SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(all, eRender, eConsole, &now)) && SUCCEEDED(IMMDevice_GetId(now, &is)) && SUCCEEDED(IMMDevice_GetId(l->device, &was)) && wcscmp(was, is) != 0;
    CoTaskMemFree(was);
    CoTaskMemFree(is);
    RELEASE(now);
    RELEASE(all);
    return moved;
}

static void listen_on(void *context) {
    Listening *l = context;
    SetThreadDescription(GetCurrentThread(), L"livebeat audio");
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    DWORD task = 0;
    HANDLE kept = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    const HANDLE both[2] = {l->stop, l->filled};
    double looked = seconds_now();
    // An output that plays nothing never calls, so this also looks by itself.
    while (WaitForMultipleObjects(2, both, FALSE, 20) != WAIT_OBJECT_0) {
        HRESULT hr = l->capture ? hear(l) : E_FAIL;
        if (seconds_now() - looked < 1.0) continue;
        looked = seconds_now();
        // Unplugged, or its settings were changed: it may come back, or another output plays now.
        if (FAILED(hr) || plays_elsewhere(l)) {
            close_device(l);
            if (SUCCEEDED(open_device(l))) heard_rate(l->rate);
            else close_device(l);
        }
    }
    close_device(l);
    if (kept) AvRevertMmThreadCharacteristics(kept);
    CoUninitialize();
}

static void free_listening(Listening *l) {
    if (!l) return;
    if (l->filled) CloseHandle(l->filled);
    if (l->stop) CloseHandle(l->stop);
    CoTaskMemFree(l->input.id);
    free(l);
}

// Whether `text` contains `part`, whatever the capitals.
static bool contains(const char *text, const char *part) {
    wchar_t *whole = wide((const uint8_t *)text, strlen(text)), *some = wide((const uint8_t *)part, strlen(part));
    const bool found = whole && some && some[0] && FindNLSStringEx(LOCALE_NAME_USER_DEFAULT, FIND_FROMSTART | LINGUISTIC_IGNORECASE, whole, -1, some, -1, NULL, NULL, NULL, 0) >= 0;
    free(whole);
    free(some);
    return found;
}

uint64_t viz_audio_start(const uint8_t *name, size_t name_len) {
    char wanted[NAME];
    if (name_len >= sizeof wanted) {
        viz_fail("the input's name is too long");
        return 0;
    }
    memcpy(wanted, name, name_len);
    wanted[name_len] = 0;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    Input inputs[MAX_DEVICES];
    const uint32_t count = list_inputs(inputs);
    uint32_t chosen = count;
    for (uint32_t i = 0; i < count; i++) {
        if (strcmp(inputs[i].name, wanted) == 0) {
            chosen = i;
            break;
        }
        if (chosen == count && contains(inputs[i].name, wanted)) chosen = i;
    }
    Listening *l = NULL;
    if (chosen == count) {
        char names[2048];
        join_names(inputs, count, ", ", names, sizeof names);
        viz_fail("no input device matches \"%s\"; found: %s", wanted, names);
    } else if ((l = calloc(1, sizeof *l))) {
        l->input = inputs[chosen];
        inputs[chosen].id = NULL;
        l->filled = CreateEventW(NULL, FALSE, FALSE, NULL);
        l->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
        HRESULT hr = open_device(l);
        if (FAILED(hr)) {
            if (hr == E_ACCESSDENIED) viz_fail("Windows blocks audio input; allow it in Settings under Privacy & security, Microphone");
            else viz_fail("could not listen to \"%s\": %s", l->input.name, what_failed(hr));
            close_device(l);
            free_listening(l);
            l = NULL;
        }
    }
    let_inputs_go(inputs, count);
    if (l) {
        viz_audio_stop(); // two devices must never write the ring at once
        heard_rate(l->rate);
        l->thread = (HANDLE)_beginthreadex(NULL, 0, (unsigned (*)(void *))(void *)listen_on, l, 0, NULL);
        if (!l->thread) {
            viz_fail("could not start listening");
            close_device(l);
            free_listening(l);
            l = NULL;
        }
        listening = l;
    }
    CoUninitialize();
    return l != NULL;
}

void viz_audio_stop(void) {
    if (!listening) return;
    SetEvent(listening->stop);
    WaitForSingleObject(listening->thread, INFINITE);
    CloseHandle(listening->thread);
    free_listening(listening);
    listening = NULL;
}
