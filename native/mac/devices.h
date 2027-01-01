// The audio devices of macOS, for audio.m and song.m. The window's thread only.
#import "../sound.h"

#import <CoreAudio/CoreAudio.h>
#import <Foundation/Foundation.h>

enum { MAX_DEVICES = 64 };
UInt32 audio_devices(AudioObjectPropertyScope scope, AudioObjectID found[MAX_DEVICES]); // those with an input or an output
NSString *audio_name(AudioObjectID id);
NSString *audio_names(const AudioObjectID *all, UInt32 count, NSString *separator);
// The one called `wanted`, or else the first whose name contains it.
AudioObjectID audio_called(const AudioObjectID *all, UInt32 count, NSString *wanted);
AudioObjectID heard_device(void); // the input in use, or kAudioObjectUnknown, also for what other apps play
