// Live input: one CoreAudio device, or what all other apps play, mixed down to mono for ../sound.c.
#import "devices.h"

#import <AVFoundation/AVFoundation.h>
#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>

// Whatever the Mac plays through any of its outputs, without what Livebeat plays itself. The first one in the list, and
// the start of `Settings.input` in settings.blood.
static NSString *const ALL_IT_PLAYS = @"What this Mac plays";

static AudioObjectID device = kAudioObjectUnknown;
static AudioObjectID tap = kAudioObjectUnknown; // what `device` gets its sound from when that is all the Mac plays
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
    // Each in a buffer of its own: one after the other, as `heard_put` takes them.
    enum { ROOM = 4096 };
    float all[ROOM];
    if (channels > ROOM) return noErr;
    for (UInt32 f = 0, held = 0; f < frames; f++) {
        for (UInt32 b = 0; b < input->mNumberBuffers; b++) {
            const float *samples = input->mBuffers[b].mData;
            UInt32 n = input->mBuffers[b].mNumberChannels;
            for (UInt32 c = 0; c < n; c++) all[held++] = samples ? samples[f * n + c] : 0.0f;
        }
        if (held + channels > ROOM || f + 1 == frames) heard_put(all, channels, held / channels), held = 0;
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
        if (tap != kAudioObjectUnknown && devices[i] == device) continue; // only there for the tap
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

AudioObjectID heard_device(void) { return tap == kAudioObjectUnknown ? device : kAudioObjectUnknown; }

static uint64_t write_names(AudioObjectPropertyScope scope, uint8_t *out, size_t cap) {
    @autoreleasepool {
        AudioObjectID all[MAX_DEVICES];
        NSString *devices = audio_names(all, audio_devices(scope, all), @"\n");
        if (scope == kAudioObjectPropertyScopeInput) devices = devices.length ? [NSString stringWithFormat:@"%@\n%@", ALL_IT_PLAYS, devices] : ALL_IT_PLAYS;
        const char *names = devices.UTF8String;
        size_t len = strlen(names);
        memcpy(out, names, len < cap ? len : cap);
        return len < cap ? len : cap;
    }
}

uint64_t viz_audio_inputs(uint8_t *out, size_t cap) { return write_names(kAudioObjectPropertyScopeInput, out, cap); }
uint64_t viz_audio_outputs(uint8_t *out, size_t cap) { return write_names(kAudioObjectPropertyScopeOutput, out, cap); }

// Makes a tap on what every other app plays, and a device of nothing but that, which only this process sees. It needs no
// output of its own, so it goes on while the user changes over to another one.
static OSStatus open_tap(AudioObjectID *made_tap, AudioObjectID *made_device) {
    AudioObjectPropertyAddress of_pid = address(kAudioHardwarePropertyTranslatePIDToProcessObject, kAudioObjectPropertyScopeGlobal);
    pid_t pid = getpid();
    AudioObjectID this_app = kAudioObjectUnknown;
    UInt32 size = sizeof this_app;
    OSStatus status = AudioObjectGetPropertyData(kAudioObjectSystemObject, &of_pid, sizeof pid, &pid, &size, &this_app);
    if (status != noErr) return status;
    if (this_app == kAudioObjectUnknown) return kAudioHardwareBadObjectError; // it would hear itself
    CATapDescription *all = [[CATapDescription alloc] initStereoGlobalTapButExcludeProcesses:@[@(this_app)]];
    all.name = ALL_IT_PLAYS;
    all.privateTap = YES;
    status = AudioHardwareCreateProcessTap(all, made_tap);
    if (status != noErr) return status;
    NSDictionary *about = @{
        @kAudioAggregateDeviceNameKey: ALL_IT_PLAYS, @kAudioAggregateDeviceUIDKey: NSUUID.UUID.UUIDString, @kAudioAggregateDeviceIsPrivateKey: @YES,
        @kAudioAggregateDeviceTapListKey: @[@{@kAudioSubTapUIDKey: all.UUID.UUIDString}],
    };
    return AudioHardwareCreateAggregateDevice((__bridge CFDictionaryRef)about, made_device);
}

static void close_tap(AudioObjectID its_tap, AudioObjectID its_device) {
    if (its_tap == kAudioObjectUnknown) return;
    if (its_device != kAudioObjectUnknown) AudioHardwareDestroyAggregateDevice(its_device);
    AudioHardwareDestroyProcessTap(its_tap);
}

uint64_t viz_audio_start(const uint8_t *name, size_t name_len) {
    @autoreleasepool {
        NSString *wanted = viz_string(name, name_len);
        AudioObjectID chosen = kAudioObjectUnknown, chosen_tap = kAudioObjectUnknown;
        if ([wanted isEqualToString:ALL_IT_PLAYS]) {
            OSStatus status = open_tap(&chosen_tap, &chosen);
            if (status != noErr) {
                viz_fail("could not listen to what this Mac plays (CoreAudio error %d)", (int)status);
                close_tap(chosen_tap, chosen);
                return 0;
            }
        } else {
            AVAuthorizationStatus allowed = [AVCaptureDevice authorizationStatusForMediaType:AVMediaTypeAudio];
            if (allowed == AVAuthorizationStatusDenied || allowed == AVAuthorizationStatusRestricted) {
                viz_fail("macOS does not allow audio input; change that in System Settings under Privacy & Security, Microphone, for Livebeat or the app you start it from, and start it again");
                return 0;
            }
            AudioObjectID inputs[MAX_DEVICES];
            UInt32 count = audio_devices(kAudioObjectPropertyScopeInput, inputs);
            chosen = audio_called(inputs, count, wanted);
            if (chosen == kAudioObjectUnknown) {
                viz_fail("no input device matches \"%s\"; found: %s, %s", wanted.UTF8String, ALL_IT_PLAYS.UTF8String, audio_names(inputs, count, @", ").UTF8String);
                return 0;
            }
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
            close_tap(chosen_tap, chosen);
            return 0;
        }
        device = chosen;
        tap = chosen_tap;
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
    close_tap(tap, device);
    io_proc = NULL;
    device = tap = kAudioObjectUnknown;
}
