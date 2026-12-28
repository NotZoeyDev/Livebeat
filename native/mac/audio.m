// Live input: one CoreAudio device mixed down to mono into a lock-free ring.
#import "../viz.h"

#import <AVFoundation/AVFoundation.h>
#import <CoreAudio/CoreAudio.h>
#import <stdatomic.h>

enum { RING = 1 << 16, MAX_DEVICES = 64 };

static float ring[RING];
static atomic_ullong written; // by the audio thread
static uint64_t consumed;     // by the one reader
static AudioObjectID device = kAudioObjectUnknown;
static AudioDeviceIOProcID io_proc;
static _Atomic float sample_rate = 48000.0f; // until an input starts, which can wait for permission or never happen

static AudioObjectPropertyAddress address(AudioObjectPropertySelector selector, AudioObjectPropertyScope scope) {
    return (AudioObjectPropertyAddress){selector, scope, kAudioObjectPropertyElementMain};
}

// Real-time thread: no locks, no allocation, no Objective-C.
static OSStatus capture(AudioObjectID id, const AudioTimeStamp *now, const AudioBufferList *input, const AudioTimeStamp *input_time,
                        AudioBufferList *output, const AudioTimeStamp *output_time, void *context) {
    if (input->mNumberBuffers == 0 || input->mBuffers[0].mNumberChannels == 0) return noErr;
    UInt32 channels = 0;
    for (UInt32 b = 0; b < input->mNumberBuffers; b++) channels += input->mBuffers[b].mNumberChannels;
    UInt32 frames = input->mBuffers[0].mDataByteSize / (input->mBuffers[0].mNumberChannels * sizeof(float));
    uint64_t at = atomic_load_explicit(&written, memory_order_relaxed);
    for (UInt32 f = 0; f < frames; f++) {
        float sum = 0.0f;
        for (UInt32 b = 0; b < input->mNumberBuffers; b++) {
            const float *samples = input->mBuffers[b].mData;
            UInt32 n = input->mBuffers[b].mNumberChannels;
            if (samples) for (UInt32 c = 0; c < n; c++) sum += samples[f * n + c];
        }
        ring[(at + f) % RING] = sum / (float)channels;
    }
    atomic_store_explicit(&written, at + frames, memory_order_release);
    return noErr;
}

static bool has_input(AudioObjectID id) {
    AudioObjectPropertyAddress streams = address(kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput);
    UInt32 size = 0;
    return AudioObjectGetPropertyDataSize(id, &streams, 0, NULL, &size) == noErr && size > 0;
}

static NSString *name_of(AudioObjectID id) {
    AudioObjectPropertyAddress name = address(kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal);
    CFStringRef text = NULL;
    UInt32 size = sizeof text;
    if (AudioObjectGetPropertyData(id, &name, 0, NULL, &size, &text) != noErr || !text) return @"";
    return CFBridgingRelease(text);
}

static UInt32 list_inputs(AudioObjectID inputs[MAX_DEVICES]) {
    AudioObjectID devices[MAX_DEVICES];
    UInt32 size = sizeof devices, count = 0;
    AudioObjectPropertyAddress all = address(kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &all, 0, NULL, &size, devices) != noErr) return 0;
    for (UInt32 i = 0; i < size / sizeof *devices; i++) {
        if (has_input(devices[i])) inputs[count++] = devices[i];
    }
    return count;
}

static NSString *input_names(const AudioObjectID *inputs, UInt32 count, NSString *separator) {
    NSMutableArray<NSString *> *names = [NSMutableArray array];
    for (UInt32 i = 0; i < count; i++) [names addObject:name_of(inputs[i])];
    return [names componentsJoinedByString:separator];
}

uint64_t viz_audio_inputs(uint8_t *out, size_t cap) {
    @autoreleasepool {
        AudioObjectID inputs[MAX_DEVICES];
        UInt32 count = list_inputs(inputs);
        const char *names = input_names(inputs, count, @"\n").UTF8String;
        size_t len = strlen(names);
        memcpy(out, names, len < cap ? len : cap);
        return len;
    }
}

uint64_t viz_audio_start(const uint8_t *name, size_t name_len) {
    @autoreleasepool {
        AVAuthorizationStatus allowed = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
        if (allowed == AVAuthorizationStatusDenied || allowed == AVAuthorizationStatusRestricted) {
            viz_fail("macOS does not allow audio input; change that in System Settings under Privacy & Security, Microphone, for Livebeat or the app you start it from, and start it again");
            return 0;
        }
        NSString *wanted = viz_string(name, name_len);
        AudioObjectID inputs[MAX_DEVICES];
        UInt32 count = list_inputs(inputs);
        AudioObjectID chosen = kAudioObjectUnknown;
        for (UInt32 i = 0; i < count && wanted; i++) {
            NSString *title = name_of(inputs[i]);
            if ([title isEqualToString:wanted]) {
                chosen = inputs[i];
                break;
            }
            if (chosen == kAudioObjectUnknown && [title localizedCaseInsensitiveContainsString:wanted]) chosen = inputs[i];
        }
        if (chosen == kAudioObjectUnknown) {
            viz_fail("no input device matches \"%s\"; found: %s", wanted.UTF8String, input_names(inputs, count, @", ").UTF8String);
            return 0;
        }

        double rate = 0.0;
        UInt32 size = sizeof rate;
        AudioDeviceIOProcID proc = NULL;
        AudioObjectPropertyAddress nominal = address(kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal);
        OSStatus status = AudioObjectGetPropertyData(chosen, &nominal, 0, NULL, &size, &rate);
        if (status == noErr) status = AudioDeviceCreateIOProcID(chosen, capture, NULL, &proc);
        if (status == noErr) {
            viz_audio_stop(); // two devices must never write the ring at once
            status = AudioDeviceStart(chosen, proc);
        }
        if (status != noErr) {
            viz_fail("could not listen to \"%s\" (CoreAudio error %d)", name_of(chosen).UTF8String, (int)status);
            if (proc) AudioDeviceDestroyIOProcID(chosen, proc);
            return 0;
        }
        device = chosen;
        io_proc = proc;
        atomic_store(&sample_rate, (float)rate);
        return 1;
    }
}

void viz_audio_stop(void) {
    if (io_proc) {
        AudioDeviceStop(device, io_proc);
        AudioDeviceDestroyIOProcID(device, io_proc);
    }
    io_proc = NULL;
    device = kAudioObjectUnknown;
}

float viz_audio_rate(void) { return atomic_load(&sample_rate); }

uint64_t viz_audio_read(float *out, size_t cap) {
    uint64_t end = atomic_load_explicit(&written, memory_order_acquire);
    // After a stall keep only the newest half, well clear of the samples being overwritten.
    if (end - consumed > RING / 2) consumed = end - RING / 2;
    uint64_t count = end - consumed;
    if (count > cap) count = cap;
    for (uint64_t i = 0; i < count; i++) out[i] = ring[(consumed + i) % RING];
    consumed += count;
    return count;
}
