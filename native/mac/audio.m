// Live input: one CoreAudio device mixed down to mono for ../sound.c.
#import "devices.h"

#import <AVFoundation/AVFoundation.h>

static AudioObjectID device = kAudioObjectUnknown;
static AudioDeviceIOProcID io_proc;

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
    if (input->mNumberBuffers == 1) {
        heard_put(input->mBuffers[0].mData, channels, frames);
        return noErr;
    }
    float mono[256];
    for (UInt32 f = 0, held = 0; f < frames; f++) {
        float sum = 0.0f;
        for (UInt32 b = 0; b < input->mNumberBuffers; b++) {
            const float *samples = input->mBuffers[b].mData;
            UInt32 n = input->mBuffers[b].mNumberChannels;
            if (samples) for (UInt32 c = 0; c < n; c++) sum += samples[f * n + c];
        }
        mono[held++] = sum / (float)channels;
        if (held == 256 || f + 1 == frames) heard_put(mono, 1, held), held = 0;
    }
    return noErr;
}

static bool goes(AudioObjectID id, AudioObjectPropertyScope scope) {
    AudioObjectPropertyAddress streams = address(kAudioDevicePropertyStreams, scope);
    UInt32 size = 0;
    return AudioObjectGetPropertyDataSize(id, &streams, 0, NULL, &size) == noErr && size > 0;
}

NSString *audio_name(AudioObjectID id) {
    AudioObjectPropertyAddress name = address(kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal);
    CFStringRef text = NULL;
    UInt32 size = sizeof text;
    if (AudioObjectGetPropertyData(id, &name, 0, NULL, &size, &text) != noErr || !text) return @"";
    return CFBridgingRelease(text);
}

UInt32 audio_devices(AudioObjectPropertyScope scope, AudioObjectID found[MAX_DEVICES]) {
    AudioObjectID devices[MAX_DEVICES];
    UInt32 size = sizeof devices, count = 0;
    AudioObjectPropertyAddress all = address(kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &all, 0, NULL, &size, devices) != noErr) return 0;
    for (UInt32 i = 0; i < size / sizeof *devices; i++) {
        if (goes(devices[i], scope)) found[count++] = devices[i];
    }
    return count;
}

NSString *audio_names(const AudioObjectID *all, UInt32 count, NSString *separator) {
    NSMutableArray<NSString *> *names = [NSMutableArray array];
    for (UInt32 i = 0; i < count; i++) [names addObject:audio_name(all[i])];
    return [names componentsJoinedByString:separator];
}

AudioObjectID audio_called(const AudioObjectID *all, UInt32 count, NSString *wanted) {
    AudioObjectID chosen = kAudioObjectUnknown;
    for (UInt32 i = 0; i < count && wanted; i++) {
        NSString *title = audio_name(all[i]);
        if ([title isEqualToString:wanted]) return all[i];
        if (chosen == kAudioObjectUnknown && [title localizedCaseInsensitiveContainsString:wanted]) chosen = all[i];
    }
    return chosen;
}

AudioObjectID heard_device(void) { return device; }

static uint64_t write_names(AudioObjectPropertyScope scope, uint8_t *out, size_t cap) {
    @autoreleasepool {
        AudioObjectID all[MAX_DEVICES];
        const char *names = audio_names(all, audio_devices(scope, all), @"\n").UTF8String;
        size_t len = strlen(names);
        memcpy(out, names, len < cap ? len : cap);
        return len < cap ? len : cap;
    }
}

uint64_t viz_audio_inputs(uint8_t *out, size_t cap) { return write_names(kAudioObjectPropertyScopeInput, out, cap); }
uint64_t viz_audio_outputs(uint8_t *out, size_t cap) { return write_names(kAudioObjectPropertyScopeOutput, out, cap); }

uint64_t viz_audio_start(const uint8_t *name, size_t name_len) {
    @autoreleasepool {
        AVAuthorizationStatus allowed = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
        if (allowed == AVAuthorizationStatusDenied || allowed == AVAuthorizationStatusRestricted) {
            viz_fail("macOS does not allow audio input; change that in System Settings under Privacy & Security, Microphone, for Livebeat or the app you start it from, and start it again");
            return 0;
        }
        NSString *wanted = viz_string(name, name_len);
        AudioObjectID inputs[MAX_DEVICES];
        UInt32 count = audio_devices(kAudioObjectPropertyScopeInput, inputs);
        AudioObjectID chosen = audio_called(inputs, count, wanted);
        if (chosen == kAudioObjectUnknown) {
            viz_fail("no input device matches \"%s\"; found: %s", wanted.UTF8String, audio_names(inputs, count, @", ").UTF8String);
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
            viz_fail("could not listen to \"%s\" (CoreAudio error %d)", audio_name(chosen).UTF8String, (int)status);
            if (proc) AudioDeviceDestroyIOProcID(chosen, proc);
            return 0;
        }
        device = chosen;
        io_proc = proc;
        heard_rate((float)rate);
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
