// MIDI and OSC input. Every knob, pad or address that was ever moved is a control with a key, such
// as "midi 1 cc 74" or "osc /1/fader1", and a value from 0 to 1.
#import "../viz.h"

#import <CoreMIDI/CoreMIDI.h>
#import <Foundation/Foundation.h>
#import <arpa/inet.h>
#import <crt_externs.h>
#import <os/lock.h>
#import <pthread.h>
#import <spawn.h>
#import <stdatomic.h>
#import <sys/socket.h>
#import <sys/wait.h>
#import <unistd.h>

enum { MAX_CONTROLS = 1024, KEY = 128, QUEUE = 256 };

static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT; // guards the tables below
static struct { char key[KEY], from[KEY]; float value, peak; } controls[MAX_CONTROLS]; // `from` is the MIDI device
static uint32_t control_count;
static int touched = -1;
static struct { char address[KEY]; float value; } queue[QUEUE]; // for the app itself, "/livebeat/..."
static uint32_t queued;

static int find(const char *key) {
    for (uint32_t i = 0; i < control_count; i++) {
        if (strcmp(controls[i].key, key) == 0) return (int)i;
    }
    if (control_count == MAX_CONTROLS || strlen(key) >= KEY) return -1;
    strcpy(controls[control_count].key, key);
    return (int)control_count++;
}

static char sources[64][KEY]; // the names of the MIDI inputs

// `source` is the place in `sources` from 1, or 0 for OSC.
static void move(const char *key, float value, size_t source) {
    os_unfair_lock_lock(&lock);
    int i = find(key);
    if (i >= 0) {
        if (source > 0) strcpy(controls[i].from, sources[source - 1]);
        controls[i].value = value;
        controls[i].peak = MAX(controls[i].peak, value);
        // Letting go of a pad is not touching it.
        if (value > 0.0f || !strstr(key, " note ")) touched = i;
    }
    os_unfair_lock_unlock(&lock);
}

uint64_t viz_control(const uint8_t *key, size_t key_len) {
    char text[KEY];
    if (key_len >= KEY) return UINT64_MAX;
    memcpy(text, key, key_len);
    text[key_len] = 0;
    os_unfair_lock_lock(&lock);
    int i = find(text);
    os_unfair_lock_unlock(&lock);
    return i < 0 ? UINT64_MAX : (uint64_t)i;
}

uint64_t viz_controls_read(float *out, size_t cap) {
    os_unfair_lock_lock(&lock);
    size_t count = MIN(control_count, cap);
    for (size_t i = 0; i < count; i++) {
        // A tap shorter than one frame must still be seen once.
        out[i] = controls[i].peak;
        controls[i].peak = controls[i].value;
    }
    os_unfair_lock_unlock(&lock);
    return count;
}

uint64_t viz_control_touched(uint8_t *out, size_t cap) {
    os_unfair_lock_lock(&lock);
    size_t len = touched < 0 ? 0 : strlen(controls[touched].key);
    if (len <= cap && len > 0) memcpy(out, controls[touched].key, len);
    touched = -1;
    os_unfair_lock_unlock(&lock);
    return len <= cap ? len : 0;
}

uint64_t viz_control_from(uint64_t place, uint8_t *out, size_t cap) {
    os_unfair_lock_lock(&lock);
    size_t len = place < control_count ? MIN(strlen(controls[place].from), cap) : 0;
    memcpy(out, controls[place < control_count ? place : 0].from, len);
    os_unfair_lock_unlock(&lock);
    return len;
}

// --- MIDI ---------------------------------------------------------------------------------

enum { MIDI_UNTRIED = 1, MIDI_READY = 0 }; // CoreMIDI's errors are all negative
static MIDIClientRef client;
static MIDIPortRef port, back;

static void hear_midi(uint32_t word, size_t source) {
    if (word >> 28 != 2) return; // only MIDI 1.0 channel messages, which the port asks for
    uint32_t status = word >> 20 & 0xF, channel = (word >> 16 & 0xF) + 1, a = word >> 8 & 0x7F, b = word & 0x7F;
    char key[KEY];
    switch (status) {
        case 0x8:
        case 0x9:
            snprintf(key, sizeof key, "midi %u note %u", channel, a);
            move(key, status == 0x9 ? b / 127.0f : 0.0f, source);
            break;
        case 0xB:
            snprintf(key, sizeof key, "midi %u cc %u", channel, a);
            move(key, b / 127.0f, source);
            break;
        case 0xE:
            snprintf(key, sizeof key, "midi %u bend", channel);
            move(key, (float)(b << 7 | a) / 16383.0f, source);
            break;
        default: break;
    }
}

// What people call a source or destination, empty when it does not say.
static void name_of(MIDIEndpointRef endpoint, char name[KEY]) {
    CFStringRef text = NULL;
    name[0] = 0;
    if (MIDIObjectGetStringProperty(endpoint, kMIDIPropertyDisplayName, &text) != noErr || !text) return;
    if (!CFStringGetCString(text, name, KEY, kCFStringEncodingUTF8)) name[0] = 0;
    CFRelease(text);
}

static void connect_sources(void) {
    for (ItemCount i = 0; i < MIDIGetNumberOfSources(); i++) {
        MIDIEndpointRef source = MIDIGetSource(i);
        bool named = i < sizeof sources / sizeof *sources;
        if (named) {
            char name[KEY];
            name_of(source, name);
            os_unfair_lock_lock(&lock);
            strcpy(sources[i], name);
            os_unfair_lock_unlock(&lock);
        }
        MIDIPortDisconnectSource(port, source); // once each, however often devices change
        MIDIPortConnectSource(port, source, (void *)(uintptr_t)(named ? i + 1 : 0));
    }
}

static atomic_int midi_state = MIDI_UNTRIED; // or the CoreMIDI error of the last try

// On the MIDI thread, which hears of devices that come later through its run loop.
static OSStatus open_midi(void) {
    OSStatus status = client ? noErr : MIDIClientCreateWithBlock(CFSTR("Livebeat"), &client, ^(const MIDINotification *note) {
        if (note->messageID == kMIDIMsgSetupChanged && port) connect_sources();
    });
    if (status != noErr) {
        client = 0;
        return status;
    }
    status = MIDIInputPortCreateWithProtocol(client, CFSTR("In"), kMIDIProtocol_1_0, &port, ^(const MIDIEventList *list, void *from) {
        const MIDIEventPacket *packet = &list->packet[0];
        for (UInt32 p = 0; p < list->numPackets; p++) {
            for (UInt32 w = 0; w < packet->wordCount; w++) hear_midi(packet->words[w], (size_t)(uintptr_t)from);
            packet = MIDIEventPacketNext(packet);
        }
    });
    if (status == noErr) connect_sources();
    // Without it pads stay dark, and everything else works.
    if (status == noErr && MIDIOutputPortCreate(client, CFSTR("Out"), &back) != noErr) back = 0;
    return status;
}

// Whether programs hear on this one what programs send to it.
static bool is_loop(MIDIEntityRef entity) {
    MIDIDeviceRef device = 0;
    CFStringRef driver = NULL;
    if (MIDIEntityGetDevice(entity, &device) != noErr || MIDIObjectGetStringProperty(device, kMIDIPropertyDriverOwner, &driver) != noErr || !driver) return false;
    bool loops = CFStringFind(driver, CFSTR("IACDriver"), 0).location != kCFNotFound;
    CFRelease(driver);
    return loops;
}

// The way back to the device whose input has that name: the output beside the input, or else one of the same name, as
// those of other apps are beside nothing.
static MIDIEndpointRef way_back(const char *device) {
    char name[KEY];
    for (ItemCount i = 0; i < MIDIGetNumberOfSources(); i++) {
        MIDIEntityRef entity = 0;
        name_of(MIDIGetSource(i), name);
        if (strcmp(name, device) != 0 || MIDIEndpointGetEntity(MIDIGetSource(i), &entity) != noErr || !entity) continue;
        if (is_loop(entity)) return 0;
        if (MIDIEntityGetNumberOfDestinations(entity) > 0) return MIDIEntityGetDestination(entity, 0);
    }
    for (ItemCount i = 0; i < MIDIGetNumberOfDestinations(); i++) {
        name_of(MIDIGetDestination(i), name);
        if (strcmp(name, device) == 0) return MIDIGetDestination(i);
    }
    return 0;
}

// The helper: takes hold of the system's MIDI service, says how that went, and lets go when its input closes.
void viz_midi_hold(void) {
    MIDIClientRef held = 0;
    int32_t status = MIDIClientCreateWithBlock(CFSTR("Livebeat helper"), &held, NULL);
    if (write(STDOUT_FILENO, &status, sizeof status) != sizeof status || status != noErr) return;
    char nothing;
    while (read(STDIN_FILENO, &nothing, 1) > 0) { }
}

// The MIDI service ends five seconds after its last user is gone, and a program that comes in that moment is
// refused for as long as it runs. So a helper goes first: it can be refused and replaced, and once it is in,
// the service stays up. Returns how it went; closing `*leash` ends the helper.
static OSStatus send_helper(int *leash, pid_t *helper) {
    char program[PATH_MAX] = {0};
    if (viz_program((uint8_t *)program, sizeof program - 1) == 0) return kMIDIUnknownError;
    int in[2], out[2];
    if (pipe(in) != 0) return kMIDIUnknownError;
    if (pipe(out) != 0) {
        close(in[0]), close(in[1]);
        return kMIDIUnknownError;
    }
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t only_these;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, in[0], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&actions, out[1], STDOUT_FILENO);
    posix_spawnattr_init(&only_these);
    posix_spawnattr_setflags(&only_these, POSIX_SPAWN_CLOEXEC_DEFAULT);
    char *const words[] = {program, "hold-midi", NULL};
    bool sent = posix_spawn(helper, program, &actions, &only_these, words, *_NSGetEnviron()) == 0;
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&only_these);
    close(in[0]);
    close(out[1]);
    int32_t status = kMIDIUnknownError;
    if (sent && read(out[0], &status, sizeof status) != sizeof status) status = kMIDIUnknownError;
    close(out[0]);
    *leash = in[1];
    if (!sent) *helper = 0;
    return status;
}

static void *run_midi(void *unused) {
    @autoreleasepool {
        while (true) {
            int leash = -1;
            pid_t helper = 0;
            OSStatus status = send_helper(&leash, &helper);
            if (status == noErr) status = open_midi();
            if (leash >= 0) close(leash);
            if (helper > 0) waitpid(helper, NULL, 0);
            atomic_store(&midi_state, status == noErr ? MIDI_READY : (int)status);
            if (status == noErr) break;
            sleep(1);
        }
        [NSRunLoop.currentRunLoop addPort:[NSPort port] forMode:NSDefaultRunLoopMode];
        while (true) CFRunLoopRun();
    }
    return NULL;
}

uint64_t viz_midi_start(void) {
    static pthread_t thread;
    if (!thread && pthread_create(&thread, NULL, run_midi, NULL) != 0) {
        viz_fail("MIDI is not available");
        return 0;
    }
    int state = atomic_load(&midi_state);
    if (state == MIDI_READY || state == MIDI_UNTRIED) return 1;
    viz_fail("MIDI is not ready yet, trying again (CoreMIDI error %d)", state);
    return 0;
}

uint64_t viz_midi_send(const uint8_t *device, size_t device_len, uint32_t message) {
    if (atomic_load(&midi_state) != MIDI_READY || !back || device_len == 0 || device_len >= KEY) return 0;
    char name[KEY];
    memcpy(name, device, device_len);
    name[device_len] = 0;
    MIDIEndpointRef to = way_back(name);
    if (!to) return 0;
    const MIDIMessage_32 word = MIDI1UPChannelVoiceMessage(0, message >> 4 & 0xF, message & 0xF, message >> 8 & 0x7F, message >> 16 & 0x7F);
    MIDIEventList list;
    MIDIEventPacket *packet = MIDIEventListInit(&list, kMIDIProtocol_1_0);
    packet = MIDIEventListAdd(&list, sizeof list, packet, 0, 1, &word);
    return packet && MIDISendEventList(back, to, &list) == noErr;
}

uint64_t viz_midi_inputs(uint8_t *out, size_t cap) {
    if (atomic_load(&midi_state) != MIDI_READY) return 0; // asking would wait for the service
    @autoreleasepool {
        NSMutableArray<NSString *> *names = [NSMutableArray array];
        for (ItemCount i = 0; i < MIDIGetNumberOfSources(); i++) {
            CFStringRef name = NULL;
            if (MIDIObjectGetStringProperty(MIDIGetSource(i), kMIDIPropertyDisplayName, &name) == noErr && name) [names addObject:CFBridgingRelease(name)];
        }
        const char *text = [names componentsJoinedByString:@"\n"].UTF8String;
        size_t len = strlen(text);
        memcpy(out, text, MIN(len, cap));
        return len;
    }
}

// --- OSC ----------------------------------------------------------------------------------

static void hear_osc(const char *address, float value) {
    if (strncmp(address, "/livebeat/", 10) != 0) {
        char key[KEY];
        if (snprintf(key, sizeof key, "osc %s", address) < KEY) move(key, value, 0);
        return;
    }
    os_unfair_lock_lock(&lock);
    uint32_t i = 0;
    while (i < queued && strcmp(queue[i].address, address) != 0) i++;
    // Only the newest value of a fader matters.
    if (i < QUEUE && strlen(address) < KEY) {
        if (i == queued) queued++;
        strcpy(queue[i].address, address);
        queue[i].value = value;
    }
    os_unfair_lock_unlock(&lock);
}

static uint32_t big_endian(const uint8_t *at) { return (uint32_t)at[0] << 24 | (uint32_t)at[1] << 16 | (uint32_t)at[2] << 8 | at[3]; }

// The length of a zero-terminated string padded to four bytes, 0 when it runs past the end.
static size_t padded(const uint8_t *data, size_t len) {
    size_t n = strnlen((const char *)data, len);
    size_t whole = (n / 4 + 1) * 4;
    return n == len || whole > len ? 0 : whole;
}

// Anything on the network can send this, so every length is checked.
static void read_osc(const uint8_t *data, size_t len, int depth) {
    if (len >= 16 && memcmp(data, "#bundle", 8) == 0) {
        for (size_t at = 16; depth < 4 && at + 4 <= len;) {
            size_t size = big_endian(data + at);
            at += 4;
            if (size > len - at) return;
            read_osc(data + at, size, depth + 1);
            at += size;
        }
        return;
    }
    size_t address = len > 0 && data[0] == '/' ? padded(data, len) : 0;
    if (address == 0) return;
    float value = 1.0f; // a button that sends no number was pressed
    if (address < len && data[address] == ',') {
        const char *types = (const char *)data + address + 1;
        size_t at = padded(data + address, len - address);
        if (at == 0) return;
        at += address;
        bool found = false;
        for (; *types && !found; types++) {
            size_t size = *types == 'f' || *types == 'i' ? 4 : *types == 'd' || *types == 'h' ? 8 : 0;
            if (size > len - at) return;
            uint64_t wide = size == 8 ? (uint64_t)big_endian(data + at) << 32 | big_endian(data + at + 4) : 0;
            uint32_t bits = size == 4 ? big_endian(data + at) : 0;
            double real;
            found = true;
            switch (*types) {
                case 'f': memcpy(&value, &bits, 4); break;
                case 'i': value = (float)(int32_t)bits; break;
                case 'd': memcpy(&real, &wide, 8); value = (float)real; break;
                case 'h': value = (float)(int64_t)wide; break;
                case 'T': value = 1.0f; break;
                case 'F': value = 0.0f; break;
                case 's': {
                    size_t skip = padded(data + at, len - at);
                    if (skip == 0) return;
                    at += skip;
                    found = false;
                    break;
                }
                default: return;
            }
            at += size;
        }
    }
    if (isfinite(value)) hear_osc((const char *)data, value);
}

uint64_t viz_osc_start(uint32_t number) {
    static dispatch_source_t source;
    static dispatch_queue_t queue;
    static uint32_t bound;
    if (source && bound == number) return 1;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in at = {.sin_family = AF_INET, .sin_port = htons((uint16_t)number), .sin_addr.s_addr = INADDR_ANY};
    if (fd < 0 || number > 65535 || bind(fd, (struct sockaddr *)&at, sizeof at) != 0) {
        viz_fail("could not listen for OSC on port %u: %s", number, strerror(errno));
        if (fd >= 0) close(fd);
        return 0;
    }
    // One after the other, also while the port before is still being left.
    if (!queue) queue = dispatch_queue_create("livebeat osc", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
    if (source) dispatch_source_cancel(source);
    bound = number;
    source = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)fd, 0, queue);
    dispatch_source_set_cancel_handler(source, ^{ close(fd); });
    dispatch_source_set_event_handler(source, ^{
        static uint8_t packet[65536];
        ssize_t len;
        while ((len = recv(fd, packet, sizeof packet, MSG_DONTWAIT)) > 0) read_osc(packet, (size_t)len, 0);
    });
    dispatch_resume(source);
    return 1;
}

uint64_t viz_osc_take(uint8_t *out, size_t cap, float *value, size_t value_cap) {
    os_unfair_lock_lock(&lock);
    size_t len = 0;
    if (queued > 0 && value_cap > 0) {
        queued--;
        len = MIN(strlen(queue[queued].address), cap);
        memcpy(out, queue[queued].address, len);
        value[0] = queue[queued].value;
    }
    os_unfair_lock_unlock(&lock);
    return len;
}
