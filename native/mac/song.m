// Reads audio files with AudioToolbox, and plays through whatever output macOS uses now. For ../sound.c.
#import "devices.h"

#import <AudioToolbox/AudioToolbox.h>

struct Song {
    ExtAudioFileRef file;
    double rate;
    uint32_t channels;
};

Song *song_open(const uint8_t *path, size_t len, SongShape *shape) {
    @autoreleasepool {
        NSString *file = viz_string(path, len).stringByExpandingTildeInPath;
        bool is_folder = false;
        if (!file || ![NSFileManager.defaultManager fileExistsAtPath:file isDirectory:&is_folder] || is_folder) {
            viz_fail("there is no audio file at %.*s", (int)len, (const char *)path);
            return NULL;
        }
        Song *s = calloc(1, sizeof *s);
        AudioStreamBasicDescription kind = {0};
        SInt64 frames = 0;
        UInt32 size = sizeof kind, frames_size = sizeof frames;
        OSStatus status = s ? ExtAudioFileOpenURL((__bridge CFURLRef)[NSURL fileURLWithPath:file], &s->file) : kAudio_MemFullError;
        if (status == noErr) status = ExtAudioFileGetProperty(s->file, kExtAudioFileProperty_FileDataFormat, &size, &kind);
        if (status == noErr && (kind.mChannelsPerFrame == 0 || kind.mChannelsPerFrame > MOST_CHANNELS || !(kind.mSampleRate > 0))) status = kAudioFormatUnsupportedDataFormatError;
        if (status == noErr) {
            s->rate = kind.mSampleRate;
            s->channels = kind.mChannelsPerFrame;
            const UInt32 frame = s->channels * sizeof(float);
            const AudioStreamBasicDescription wanted = {
                .mSampleRate = s->rate, .mFormatID = kAudioFormatLinearPCM, .mFormatFlags = kAudioFormatFlagsNativeFloatPacked,
                .mBytesPerPacket = frame, .mFramesPerPacket = 1, .mBytesPerFrame = frame, .mChannelsPerFrame = s->channels, .mBitsPerChannel = 32,
            };
            status = ExtAudioFileSetProperty(s->file, kExtAudioFileProperty_ClientDataFormat, sizeof wanted, &wanted);
        }
        if (status == noErr) status = ExtAudioFileGetProperty(s->file, kExtAudioFileProperty_FileLengthFrames, &frames_size, &frames);
        if (status != noErr || frames <= 0) {
            viz_fail("macOS cannot play %s; save it as MP3, M4A, WAV, AIFF or FLAC", file.lastPathComponent.UTF8String);
            if (s) song_close(s);
            return NULL;
        }
        *shape = (SongShape){.rate = s->rate, .seconds = (double)frames / s->rate, .channels = s->channels};
        return s;
    }
}

size_t song_read(Song *s, float *samples, size_t frames) {
    size_t done = 0;
    while (done < frames) {
        UInt32 count = (UInt32)(frames - done);
        AudioBufferList into = {.mNumberBuffers = 1, .mBuffers = {{s->channels, count * s->channels * (UInt32)sizeof(float), samples + done * s->channels}}};
        if (ExtAudioFileRead(s->file, &count, &into) != noErr || count == 0) break;
        done += count;
    }
    return done;
}

bool song_seek(Song *s, double second) { return ExtAudioFileSeek(s->file, (SInt64)(second * s->rate)) == noErr; }

void song_close(Song *s) {
    if (s->file) ExtAudioFileDispose(s->file);
    free(s);
}

// --- The speakers -------------------------------------------------------------------------

static AudioUnit speaker; // follows the user to another output by itself, unless one was named
static AudioObjectID opened; // the one that was, or kAudioObjectUnknown
static char opened_name[256];

static OSStatus fill(void *context, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *when, UInt32 bus, UInt32 frames, AudioBufferList *out) {
    speaker_fill(out->mBuffers[0].mData, frames);
    return noErr;
}

static UInt32 number_of(AudioObjectID id, AudioObjectPropertySelector selector, AudioObjectPropertyScope scope) {
    const AudioObjectPropertyAddress at = {selector, scope, kAudioObjectPropertyElementMain};
    UInt32 value = 0, size = sizeof value;
    return AudioObjectGetPropertyData(id, &at, 0, NULL, &size, &value) == noErr ? value : 0;
}

// The output with this name, or the one macOS uses now without a name.
static AudioObjectID output_called(const char *name) {
    if (!*name) return number_of(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal);
    @autoreleasepool {
        AudioObjectID all[MAX_DEVICES];
        const UInt32 count = audio_devices(kAudioObjectPropertyScopeOutput, all);
        for (UInt32 i = 0; i < count; i++) if ([audio_name(all[i]) isEqualToString:@(name)]) return all[i];
    }
    return kAudioObjectUnknown;
}

bool speaker_lost(void) { return opened != kAudioObjectUnknown && output_called(opened_name) != opened; }

static NSString *uid_of(AudioObjectID id) {
    const AudioObjectPropertyAddress at = {kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    CFStringRef uid = NULL;
    UInt32 size = sizeof uid;
    return AudioObjectGetPropertyData(id, &at, 0, NULL, &size, &uid) == noErr && uid ? CFBridgingRelease(uid) : @"";
}

bool speaker_loops(const char *name) {
    const AudioObjectID in = heard_device(), out = output_called(name);
    if (in == kAudioObjectUnknown || out == kAudioObjectUnknown) return false;
    @autoreleasepool {
        // Several outputs can be one, made in Audio MIDI Setup, and the input may be among them.
        const AudioObjectPropertyAddress parts = {kAudioAggregateDevicePropertyFullSubDeviceList, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        CFArrayRef all = NULL;
        UInt32 size = sizeof all;
        NSArray<NSString *> *uids = AudioObjectHasProperty(out, &parts) && AudioObjectGetPropertyData(out, &parts, 0, NULL, &size, &all) == noErr && all ? CFBridgingRelease(all) : @[];
        if (in == out || [uids containsObject:uid_of(in)]) {
            viz_fail("Livebeat would hear itself, as its input %s gets what plays on %s; pick another output", audio_name(in).UTF8String, audio_name(out).UTF8String);
            return true;
        }
        if (number_of(in, kAudioDevicePropertyTransportType, kAudioObjectPropertyScopeGlobal) == kAudioDeviceTransportTypeBuiltIn && number_of(out, kAudioDevicePropertyDataSource, kAudioObjectPropertyScopeOutput) == 'ispk') {
            viz_fail("%s would hear %s and howl; use headphones or another input", audio_name(in).UTF8String, audio_name(out).UTF8String);
            return true;
        }
    }
    return false;
}

bool speaker_open(double rate, const char *name) {
    const AudioObjectID device = *name ? output_called(name) : kAudioObjectUnknown;
    if (*name && device == kAudioObjectUnknown) {
        viz_fail("there is no output called \"%s\" now", name);
        return false;
    }
    const AudioComponentDescription wanted = {.componentType = kAudioUnitType_Output, .componentSubType = *name ? kAudioUnitSubType_HALOutput : kAudioUnitSubType_DefaultOutput, .componentManufacturer = kAudioUnitManufacturer_Apple};
    const AudioStreamBasicDescription format = {
        .mSampleRate = rate, .mFormatID = kAudioFormatLinearPCM, .mFormatFlags = kAudioFormatFlagsNativeFloatPacked,
        .mBytesPerPacket = 8, .mFramesPerPacket = 1, .mBytesPerFrame = 8, .mChannelsPerFrame = 2, .mBitsPerChannel = 32,
    };
    const AURenderCallbackStruct call = {.inputProc = fill};
    AudioComponent kind = AudioComponentFindNext(NULL, &wanted);
    AudioUnit unit = NULL;
    OSStatus status = kind ? AudioComponentInstanceNew(kind, &unit) : kAudioUnitErr_NoConnection;
    if (status == noErr && *name) status = AudioUnitSetProperty(unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &device, sizeof device);
    if (status == noErr) status = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &format, sizeof format);
    if (status == noErr) status = AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &call, sizeof call);
    if (status == noErr) status = AudioUnitInitialize(unit);
    if (status == noErr) status = AudioOutputUnitStart(unit);
    if (status != noErr) {
        viz_fail("macOS could not play through %s (CoreAudio error %d)", *name ? name : "its output", (int)status);
        if (unit) AudioComponentInstanceDispose(unit);
        return false;
    }
    speaker = unit;
    opened = device;
    snprintf(opened_name, sizeof opened_name, "%s", name);
    return true;
}

void speaker_close(void) {
    if (!speaker) return;
    AudioOutputUnitStop(speaker);
    AudioUnitUninitialize(speaker);
    AudioComponentInstanceDispose(speaker);
    speaker = NULL;
    opened = kAudioObjectUnknown;
}

double speaker_delay(void) {
    const AudioObjectID device = opened != kAudioObjectUnknown ? opened : output_called("");
    const AudioObjectPropertyAddress nominal = {kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    const AudioObjectPropertyAddress streams = {kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput, kAudioObjectPropertyElementMain};
    double rate = 0.0;
    UInt32 size = sizeof rate;
    if (!device || AudioObjectGetPropertyData(device, &nominal, 0, NULL, &size, &rate) != noErr || !(rate > 0.0)) return -1.0;
    UInt32 frames = number_of(device, kAudioDevicePropertyLatency, kAudioObjectPropertyScopeOutput) + number_of(device, kAudioDevicePropertySafetyOffset, kAudioObjectPropertyScopeOutput)
        + number_of(device, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeOutput);
    AudioStreamID all[16], longest = 0;
    size = sizeof all;
    if (AudioObjectGetPropertyData(device, &streams, 0, NULL, &size, all) == noErr) {
        for (UInt32 i = 0; i < size / sizeof *all; i++) {
            const UInt32 more = number_of(all[i], kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal);
            if (more > longest) longest = more;
        }
    }
    return (frames + longest) / rate;
}
