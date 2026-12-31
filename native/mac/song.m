// Reads audio files with AudioToolbox, and plays through whatever output macOS uses now. For ../sound.c.
#import "../sound.h"

#import <AudioToolbox/AudioToolbox.h>
#import <CoreAudio/CoreAudio.h>
#import <Foundation/Foundation.h>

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

static AudioUnit speaker; // follows the user to another output by itself

static OSStatus fill(void *context, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *when, UInt32 bus, UInt32 frames, AudioBufferList *out) {
    speaker_fill(out->mBuffers[0].mData, frames);
    return noErr;
}

bool speaker_open(double rate) {
    const AudioComponentDescription wanted = {.componentType = kAudioUnitType_Output, .componentSubType = kAudioUnitSubType_DefaultOutput, .componentManufacturer = kAudioUnitManufacturer_Apple};
    const AudioStreamBasicDescription format = {
        .mSampleRate = rate, .mFormatID = kAudioFormatLinearPCM, .mFormatFlags = kAudioFormatFlagsNativeFloatPacked,
        .mBytesPerPacket = 8, .mFramesPerPacket = 1, .mBytesPerFrame = 8, .mChannelsPerFrame = 2, .mBitsPerChannel = 32,
    };
    const AURenderCallbackStruct call = {.inputProc = fill};
    AudioComponent kind = AudioComponentFindNext(NULL, &wanted);
    AudioUnit unit = NULL;
    OSStatus status = kind ? AudioComponentInstanceNew(kind, &unit) : kAudioUnitErr_NoConnection;
    if (status == noErr) status = AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &format, sizeof format);
    if (status == noErr) status = AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &call, sizeof call);
    if (status == noErr) status = AudioUnitInitialize(unit);
    if (status == noErr) status = AudioOutputUnitStart(unit);
    if (status != noErr) {
        viz_fail("macOS has no output to play through (CoreAudio error %d)", (int)status);
        if (unit) AudioComponentInstanceDispose(unit);
        return false;
    }
    speaker = unit;
    return true;
}

void speaker_close(void) {
    if (!speaker) return;
    AudioOutputUnitStop(speaker);
    AudioUnitUninitialize(speaker);
    AudioComponentInstanceDispose(speaker);
    speaker = NULL;
}

static UInt32 number_of(AudioObjectID id, AudioObjectPropertySelector selector, AudioObjectPropertyScope scope) {
    const AudioObjectPropertyAddress at = {selector, scope, kAudioObjectPropertyElementMain};
    UInt32 value = 0, size = sizeof value;
    return AudioObjectGetPropertyData(id, &at, 0, NULL, &size, &value) == noErr ? value : 0;
}

double speaker_delay(void) {
    // Asked of the output itself, as this runs on another thread than the one that opens and closes `speaker`.
    const AudioObjectID device = number_of(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal);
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
