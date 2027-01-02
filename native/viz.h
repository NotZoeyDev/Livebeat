// C ABI between Blood and the native layer: the files in mac/, those in win/ on Windows and those in linux/ on Linux.
// One output per process. Where this says Syphon, Windows has Spout and Linux PipeWire.
//
// Threads: `viz_pump` belongs to the main thread (Syphon discovery arrives on its run loop).
// `viz_clock_start`, `viz_clock_wait` and `viz_render` belong to one render thread.
// `viz_set_shader` may run on any thread and never stalls the render thread.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define VIZ_CHANNELS 4
#define VIZ_UNIFORM_BINDING 4 // iChannel0..3 take bindings 0..3
#define VIZ_CLOCK_STOPPED UINT64_MAX

// Byte-for-byte the std140 `VizFrame` block declared in shadertoy.blood.
typedef struct {
    float resolution[4];
    float mouse[4];
    float date[4];
    float time;
    float time_delta;
    int32_t frame;
    float sample_rate;
    float channel_resolution[VIZ_CHANNELS][4];
    float channel_time[4];
} VizFrame;
_Static_assert(sizeof(VizFrame) == 144, "VizFrame must match the std140 block");

// Twins of `Music` and `Shape` in stage/stage.blood.
typedef struct { float r, g, b, a; } VizColor;
typedef struct {
    float time, beat, bpm, energy;
    float volume, lows, mids, highs;
    float kick, snare, hat, drop;
    float build, breakdown;
    uint32_t kicks, snares;
} VizMusic;
typedef struct {
    float x, y, w, h;
    float turned, rounded, stroke, glowing;
    VizColor color;
    float detail, inner, light;
    uint32_t kind;
} VizShape;

// Pictures the shapes can show: images, then videos and folders, then full frames passes draw into.
#define VIZ_IMAGES 32
#define VIZ_MEDIA 16
#define VIZ_PICTURES 72
#define VIZ_FIRST_PICTURE (VIZ_IMAGES + VIZ_MEDIA)
#define VIZ_SLOTS (VIZ_FIRST_PICTURE + VIZ_PICTURES)
#define VIZ_SHADERS 32
#define VIZ_MESHES 64 // bodies 3D nodes show
#define VIZ_CLOUDS 8 // nodes with particles visible at once
#define VIZ_CLOUD_SIZE 100000

// What the shaders hear: the loudness of rising pitches, then one stretch of the sound itself.
#define VIZ_BARS 64
#define VIZ_WAVE 256
#define VIZ_VOICES 8 // videos whose sound something listens to
#define VIZ_EARS 5 // what the scene hears, then what comes to nodes through cables of their own

// One GPU pass, the twin of `Pass` in player.blood. `target`, `source` and `second` are slots.
enum {
    VIZ_DRAW, VIZ_TRAILS, VIZ_GLOW, VIZ_VIGNETTE, VIZ_MASK, VIZ_SHADER, VIZ_FINISH, VIZ_BLEND, VIZ_COLOUR, VIZ_KALEIDOSCOPE,
    VIZ_BLUR, VIZ_SPLIT, VIZ_MIRROR, VIZ_GLITCH, VIZ_GRADIENT,
    VIZ_STIR, VIZ_SPARKS, VIZ_MORE, VIZ_SPACE, VIZ_LAMP, VIZ_DARK, VIZ_PARTS, VIZ_STRETCH, VIZ_DEFORM, VIZ_SHADE, VIZ_SKIN, VIZ_SOLID, VIZ_TUNNEL,
    VIZ_PIXELATE, VIZ_HALFTONE, VIZ_ASCII, VIZ_EDGES, VIZ_POSTERIZE, VIZ_RECOLOUR, VIZ_WARP, VIZ_DISPLACE, VIZ_TILES, VIZ_TV, VIZ_RAYS, VIZ_CUT, VIZ_FEEDBACK, VIZ_KINDS
};
typedef struct {
    uint32_t kind, target, source, second; // VIZ_FINISH: target 0 is the output, 1 the cue and 2 the room someone edits, which only the window shows
    uint32_t first, count; // VIZ_DRAW: the shapes. VIZ_SHADER: which one, and whether `source` is a picture for it;
    // `second` is which ear it hears with, counted from 1, or 0 when nothing is connected to its sound
    // VIZ_STIR moves the particles of place `first`, born where `count` says, all anew if `second`; VIZ_SPARKS draws them.
    // VIZ_MORE only holds more settings for the 3D pass after it. VIZ_SPACE begins a room for bodies with its camera, and
    // the air in the VIZ_MORE before it. Each VIZ_LAMP lights it, going on in the VIZ_MORE before. VIZ_DARK begins the shadow of
    // one lamp, which sees the room as its settings say; the two VIZ_MORE before are `shadow_x` and on in the shaders. Each
    // VIZ_SHADE is a body that throws it, and each VIZ_SOLID one that shows, after its material and its place in two
    // VIZ_MORE: which body, how many, and in `second` 1 if `source` goes on it, 2 if it is the last, and its arrangement times 4.
    // VIZ_SKIN lets a shader, by its place in `target`, paint the body of the VIZ_SOLID right after it.
    // VIZ_PARTS says which materials of a model the bodies with SOME_PARTS after it show: a bit for each, 32 in `first` and 32
    // in `count`.
    // VIZ_STRETCH is how wide, high and deep the bodies with STRETCHED after it are, besides their size.
    // VIZ_DEFORM says how the bodies with DEFORMED after it change their shape: half of its settings are in the VIZ_MORE
    // before, `target` counts how and `count` is 1 if they turn into body `first`, whose pose is the VIZ_MORE before that.
    // With HAS_POSE there is one more VIZ_MORE before those, `pose` in native/model.h.
    float set[8];          // the effect's settings
} VizPass;
// A corner of a triangle of a body, the twin of `Corner` in solid.metal.inc.
// One that moves with bones has up to four of them, with shares that add up to 255.
typedef struct { float at[3], normal[3], uv[2]; uint32_t edges; uint8_t bones[4], weights[4]; } VizCorner;
_Static_assert(sizeof(VizCorner) == 44, "VizCorner must match Corner in solid.metal.inc");
// One particle, only ever read and written on the GPU.
typedef struct { float at[2], speed[2], age, life; uint16_t tint[4]; } VizSpark;
_Static_assert(sizeof(VizSpark) == 32, "VizSpark must match Spark in scene.metal.inc");
_Static_assert(sizeof(VizPass) == 56, "VizPass must match Pass");
_Static_assert(sizeof(VizMusic) == 64, "VizMusic must match stage.Music");
_Static_assert(sizeof(VizShape) == 64, "VizShape must match stage.Shape");

// Every `uint64_t` status is 1 on success and 0 on failure, with the reason in viz_last_error.

// An empty name opens the renderer without a Syphon server, for previews.
uint64_t viz_open(const uint8_t *name, size_t name_len, uint32_t width, uint32_t height, uint32_t max_shapes);
// Render thread, between frames: draws at another size from the next one on. What effects remember of older frames
// goes. Returns 0 when there is no memory for it, and goes on as before.
uint64_t viz_resize(uint32_t width, uint32_t height);
void viz_close(void);

// Loads an image, or finds it again if it is loaded. Returns its slot, UINT64_MAX on failure.
uint64_t viz_image_load(const uint8_t *path, size_t path_len);
// Forgets every image whose bit is not set in `slots`, so its place can be used again.
void viz_image_keep(uint64_t slots);
// Height over width.
float viz_image_aspect(uint64_t slot);

// --- Fonts: font.c, the same on every system. Window thread. ---
// A font goes by the name of its family or by its file; `style` is 1 for bold, 2 for italic and 3 for both.
// Draws these letters, UTF-8 without repeats, into one picture among the images and returns its slot, UINT64_MAX on
// failure. They are in cells, row by row, as many columns as rows or one more, white where the letter is.
uint64_t viz_font_load(const uint8_t *font, size_t font_len, uint32_t style, const uint8_t *letters, size_t letters_len);
// Where each letter of a line starts and how wide it is, in sizes of the font. Returns how many there are.
uint64_t viz_font_measure(const uint8_t *font, size_t font_len, uint32_t style, const uint8_t *line, size_t line_len, float *out, size_t cap);
// The outline of one letter as straight lines, in sizes of the font from the middle of its cell and y upwards: x, y and 1
// where a new loop starts or else 0, for each point. Returns how many points, 0 without an outline or when they do not fit.
uint64_t viz_font_outline(const uint8_t *font, size_t font_len, uint32_t style, const uint8_t *letter, size_t letter_len, float *out, size_t cap);
// The families there are, one a line and in any order.
uint64_t viz_font_names(uint8_t *out, size_t cap);

// What each system does for font.c. A font is in a file, malloc'd path, or in memory, malloc'd as well, and in one with
// several it is told by its place in the file's bytes, its number, or its PostScript name.
typedef struct { char *path; uint8_t *data; size_t len; uint32_t offset; int index; char post[128]; } VizFontFile;
bool viz_font_find(const char *family, uint32_t style, VizFontFile *found);
// Keeps a picture of premultiplied RGBA among the images under a name no file has. Without `rgba` it only looks for it.
uint64_t viz_image_put(const char *key, const uint8_t *rgba, uint32_t width, uint32_t height);

// Loads a node built from nodes/ and returns its handle, 0 on failure. Each build needs its own
// path: the dynamic loader hands back the old image for a path it already knows.
uint64_t viz_node_load(const uint8_t *path, size_t path_len);
// Copies what `stage.describe` wrote and returns the length.
uint64_t viz_node_describe(uint64_t handle, uint8_t *out, size_t cap);
// Render thread: draws from arena[source ..] into arena[out ..]; returns the shapes written.
uint64_t viz_node_draw(uint64_t handle, const VizMusic *music, const float *values, size_t value_count, VizShape *arena,
                       size_t arena_len, uint64_t source, uint64_t source_count, uint64_t out);
uint64_t viz_node_numbers(uint64_t handle, const VizMusic *music, const float *values, size_t value_count, float *out, size_t cap);
// Copies why a node was switched off and returns the length, 0 while it is fine.
uint64_t viz_node_failed(uint64_t handle, uint8_t *out, size_t cap);

// --- Controls: MIDI and OSC ---
// The place of a control such as "midi 1 cc 74" in viz_controls_read, whether it moved yet or not.
// UINT64_MAX when there are too many.
uint64_t viz_control(const uint8_t *key, size_t key_len);
// Render thread: every control's value, 0 to 1. A tap shorter than a frame still shows once.
uint64_t viz_controls_read(float *out, size_t cap);
// Copies the key of the control moved last since the previous call; returns its length or 0.
uint64_t viz_control_touched(uint8_t *out, size_t cap);
// Copies the name of the MIDI device that moved the control at a place last and returns its length, 0 while none has.
uint64_t viz_control_from(uint64_t place, uint8_t *out, size_t cap);
// Main thread. Sends one short message, its status in the lowest byte and its two numbers after that, back to the device
// of that name, such as for the light of a pad. 0 when there is none to send to. Never to one that only hands on what
// programs send, or it would come back as if someone had moved it.
uint64_t viz_midi_send(const uint8_t *device, size_t device_len, uint32_t message);
// Main thread. Listens to every MIDI input there is, also those plugged in later.
// Comes up in the background and tries until it does; ask again to hear whether it is there. 0 while it is refused.
uint64_t viz_midi_start(void);
// What this program does as `hold-midi`, the helper that viz_midi_start sends ahead.
void viz_midi_hold(void);
uint64_t viz_midi_inputs(uint8_t *out, size_t cap);
// Listens on this port, and no longer on another one from before. While it is taken the one before goes on.
uint64_t viz_osc_start(uint32_t port);
// Takes one message sent to "/livebeat/...": copies the address, writes the number, returns the
// address's length, 0 when there is none.
uint64_t viz_osc_take(uint8_t *out, size_t cap, float *value, size_t value_cap);

// Any thread: [the hour from 0 to 24, the minute and the second from 0 to 60, all with what is past of them, and the day of
// the week, 1 for Monday to 7 for Sunday], where the computer is. Lives in now.c, the same on every system.
void viz_local_time(float *out, size_t count);

// --- Scripts: scripts.c, the same on every system ---
// The place of the script of node `owner`, made if there is none yet. UINT64_MAX when there are too many.
uint64_t viz_script_place(uint64_t owner);
// Window thread: what it runs from now on, in a language by its place in LANGUAGES of scripts.blood. The same again changes
// nothing, another one ends what runs, and an empty one runs nothing. With `stays` its process goes on from run to run.
// Only call this with what the user allowed.
uint64_t viz_script_set(uint64_t place, uint32_t language, uint32_t stays, const uint8_t *text, size_t len);
// Lets go of all whose bit is not set.
void viz_script_keep(uint64_t places);
// Ends all of them and waits a moment until they are gone, before the app closes.
void viz_script_stop(void);
// Render thread, never waits: runs it with [x, y, the seconds it may take]. While one runs, the last one asked for is next.
void viz_script_fire(uint64_t place, const float *given, size_t count);
// Render thread: [the number it gave, how often its text changed, how often it ran, 1 if the last run failed, which script
// it is or 0 without one, 1 while it runs].
void viz_script_read(uint64_t place, float *out, size_t count);
// Window thread: puts its newest text on show, 1 if that is another one. Not more than ten times a second.
uint64_t viz_script_news(uint64_t place);
// Which of the two texts on show is the newer.
uint64_t viz_script_side(uint64_t place);
// Those two for 0 and 1, the last one it gave for 2, and what the last run failed with for 3. Returns the length.
uint64_t viz_script_text(uint64_t place, uint32_t which, uint8_t *out, size_t cap);

// Compiles complete Vulkan GLSL for VIZ_SHADER passes, or finds it again. Returns its place,
// UINT64_MAX on failure. With `on_body` it paints bodies for VIZ_SKIN passes, see surfaces.blood.
uint64_t viz_shader_load(const uint8_t *glsl, size_t glsl_len, uint32_t on_body);
void viz_shader_keep(uint64_t places);

// Main thread. What another app sends through Syphon, a camera, or what someone sends over NDI, by its name. It is one slot
// for all who show it, and need not be there yet: `viz_live_tend`, called about once a second, connects it when it
// comes and lets go when it leaves. Copies what is wrong now and returns its length, 0 when all is well.
// A renderer without a Syphon server shows a made-up picture instead.
enum { VIZ_LIVE_APP, VIZ_LIVE_CAMERA, VIZ_LIVE_NDI };
uint64_t viz_live_open(uint32_t kind, const uint8_t *name, size_t name_len);
uint64_t viz_live_tend(uint64_t slot, uint8_t *out, size_t cap);
// The names there are now, one a line.
uint64_t viz_live_names(uint32_t kind, uint8_t *out, size_t cap);

// --- NDI (ndi.c, the same on every system) ---
// Main thread. Sends the output over NDI as well, under this name, or no more with an empty one. With `sound` what is heard
// goes along. Called about once a second: copies what is wrong now and returns its length, 0 when all is well.
uint64_t viz_ndi_send(const uint8_t *name, size_t name_len, uint32_t sound, uint8_t *out, size_t cap);
uint64_t viz_ndi_watching(void); // how many receive it now
uint64_t viz_ndi_link(uint8_t *out, size_t cap); // where there is NDI to install

// --- Videos and folders ---
// `owner` is the node, so two nodes can play the same file at their own pace. Both return a slot,
// UINT64_MAX on failure. Nothing here ever waits for a file while a show runs.
uint64_t viz_video_open(uint64_t owner, const uint8_t *path, size_t path_len);
uint64_t viz_folder_open(uint64_t owner, const uint8_t *path, size_t path_len);
// Render thread: the second of the video to show now, on a line that runs on through every repeat.
void viz_video_want(uint64_t slot, double place);
// Render thread: the picture to show now, and the one to have ready.
void viz_folder_want(uint64_t slot, uint64_t now, uint64_t next);
// [height over width or 0 while nothing is ready, quarter turns, seconds, pictures in the folder]
void viz_media_info(uint64_t slot, float *out, size_t cap);
// Closes everything whose slot's bit is not set.
void viz_media_keep(uint64_t slots);

// Writes the names of all input devices, one per line, and returns the length.
uint64_t viz_audio_inputs(uint8_t *out, size_t cap);
// Starts capturing the input device called `name`, or else the first whose name contains it.
// The input in use stays when `name` is not found.
uint64_t viz_audio_start(const uint8_t *name, size_t name_len);
void viz_audio_stop(void);
float viz_audio_rate(void);
// Drains what is heard as mono, oldest first; returns how many samples were written.
uint64_t viz_audio_read(float *out, size_t cap);

// --- Audio files: sound.c, the same on every system, with the song.m or song.c of each ---
// All but `viz_song_set` belong to the window's thread. Either a device or a file is heard: stop the one before the other.
// Plays a file and hears that, from its start. The same one again just goes on. It is opened by another thread.
uint64_t viz_song_play(const uint8_t *path, size_t len);
void viz_song_stop(void);
// Any thread, as often as it likes: whether it plays, how loud the speakers are from 0 to 1, and whether it starts over at its
// end.
void viz_song_set(uint32_t playing, float level, uint32_t repeats);
void viz_song_seek(float share); // of its length
// Render thread, after viz_audio_read: writes the same samples once more, without the filters of the scene but through others,
// as viz_sound_filters takes them. `ear` from 0 to VIZ_EARS - 2 says who listens, as filters remember what came before. With
// a `voice` it writes what that one said last instead.
uint64_t viz_audio_also(uint32_t ear, uint64_t voice, const float *filters, size_t count, float *out, size_t cap);

// --- The sound of videos and of NDI: sound.c ---
// `owner` is the node. Returns a voice, UINT64_MAX when all are in use, and in a preview, which hears nothing. With `live`
// the path is the name of an NDI source, and what comes in from there is said, whatever the place in `viz_voice_say`.
uint64_t viz_voice_open(uint64_t owner, const uint8_t *path, size_t len, uint32_t live);
void viz_voice_keep(uint64_t voices); // closes everything whose voice's bit is not set
// Window's thread, all the time: has this voice be what Livebeat hears, in place of an input or a file. Stop those before.
// UINT64_MAX is none, to be called before another one starts.
void viz_voice_main(uint64_t voice);
// Render thread, once a frame before viz_audio_read: says the next `seconds` of sound, which end at the second `place` of a
// film `length` seconds long, on a line that runs on through every repeat, as viz_video_want takes it.
void viz_voice_say(uint64_t voice, double place, double length, float seconds);
uint64_t viz_voice_broken(uint64_t voice); // whether the file turned out to have no sound that can be read
// The user's own folder. Returns the length of its path.
uint64_t viz_home(uint8_t *out, size_t cap);
// Has a file, or with `passes` what the input brings, play through the output called `name`, or without a name through the one
// the system uses. To be called all the time, as outputs come and go. Writes why it cannot, and returns the length of that.
uint64_t viz_speaker_tend(uint32_t passes, const uint8_t *name, size_t name_len, uint8_t *problem, size_t cap);
// The names of all outputs, one a line.
uint64_t viz_audio_outputs(uint8_t *out, size_t cap);
// Render thread, every frame: at most 16 filters, 6 numbers each: which one by its place in FILTER_KINDS of sound.blood, its
// cutoff in Hz, its resonance from 0 to 1, its gain in dB, 1 if the visuals get to hear it and 1 if the speakers do.
void viz_sound_filters(const float *all, size_t count);
// Writes [the second it is at, how many it has or 0 until that is known, whether all of it has played] and what is wrong with it, whose length it returns.
uint64_t viz_song_about(float *out, size_t count, uint8_t *problem, size_t cap);

void viz_clock_start(uint32_t fps);
// Sleeps until the next frame deadline and returns its tick. Late callers skip whole ticks, so
// a gap between results is that many missed frames. Returns VIZ_CLOCK_STOPPED after a stop.
uint64_t viz_clock_wait(void);

// Runs `passes` in order and submits the frame. Returns 0 without drawing while the GPU is still
// busy with the previous frames.
uint64_t viz_render(const VizShape *shapes, size_t shape_count, const VizPass *passes,
                    size_t pass_count, const float *sound, size_t sound_len);
// Waits for the GPU, then writes the latest frame, `width` pixels wide or in full for 0. A path that
// ends in .jpg gets a JPEG, any other a PNG.
uint64_t viz_snapshot(const uint8_t *path, size_t path_len, uint32_t width);

// A small live copy of the output, or of the cue for `which` 1, for the app's own window, as an id<MTLTexture>.
// The first call turns it on. Read it again for every window frame: it alternates between textures, so the one
// being shown is never the one being drawn.
uint64_t viz_preview_texture(uint32_t which);
// The same copy as pixels, RGBA on Linux and BGRA elsewhere, VIZ_PANE_WIDTH by VIZ_PANE_HEIGHT, top row first. The windows of
// Windows and Linux cannot show a texture of ours and get these; a Mac only reads them for the small pictures of scenes.
// Returns 0 and leaves `out` alone when there is no new one since the last call. On a Mac the first call only asks for
// it, and one of the next has it, so nobody waits for the GPU.
#ifdef __APPLE__
enum { VIZ_PANE_WIDTH = 1280, VIZ_PANE_HEIGHT = 720 };
#else
enum { VIZ_PANE_WIDTH = 960, VIZ_PANE_HEIGHT = 540 };
#endif
uint64_t viz_preview_pixels(uint32_t which, uint8_t *out, size_t cap);

// Main thread. Opens the output in a window of its own, or closes it. The user can close it too, and takes it
// to full screen and back with a double click.
void viz_screen_show(uint32_t open);
uint32_t viz_screen_is_open(void);
// Main thread, once the app has a window: its picture in the Dock.
void viz_wear_icon(void);
// Main thread, once the app has a window: a double click on its title bar zooms it, or what the user chose.
void viz_mind_title_bar(void);
// Main thread, macOS only: the pointer in the app's window is an open hand (1), a closed one (2), an arrow from the top
// left to the bottom right (3), one from the bottom left to the top right (4) or `ui`'s own (0).
void viz_show_pointer(uint32_t which);
// Main thread. The app's menus, the projects File > Open Recent lists, as paths on lines of their own, and the names in
// the Examples menu, on lines as well.
// A Mac's menu bar has some of these from `ui` already, and those never come up here.
enum {
    VIZ_MENU_NEW = 1, VIZ_MENU_OPEN, VIZ_MENU_SAVE, VIZ_MENU_SAVE_AS, VIZ_MENU_CLEAR, VIZ_MENU_EXIT,
    VIZ_MENU_UNDO, VIZ_MENU_REDO, VIZ_MENU_CUT, VIZ_MENU_COPY, VIZ_MENU_PASTE, VIZ_MENU_DUPLICATE, VIZ_MENU_DELETE,
    VIZ_MENU_SELECT_ALL, VIZ_MENU_GROUP, VIZ_MENU_UNGROUP, VIZ_MENU_SKIP,
    VIZ_MENU_NEW_SCENE, VIZ_MENU_COPY_SCENE, VIZ_MENU_DELETE_SCENE, VIZ_MENU_SCENE_LEFT, VIZ_MENU_SCENE_RIGHT,
    VIZ_MENU_CUE, VIZ_MENU_GO_LIVE, VIZ_MENU_AUTO,
    VIZ_MENU_PREVIEW, VIZ_MENU_FULL_SCREEN, VIZ_MENU_ZOOM_IN, VIZ_MENU_ZOOM_OUT, VIZ_MENU_FIT, VIZ_MENU_RELOAD,
    VIZ_MENU_TIDY, VIZ_MENU_TIDY_SELECTION, VIZ_MENU_MINIMIZE, VIZ_MENU_EXPAND, VIZ_MENU_MINIMIZE_ALL, VIZ_MENU_EXPAND_ALL,
    VIZ_MENU_LEFT_BAR, VIZ_MENU_RIGHT_BAR, VIZ_MENU_ONLY_CANVAS, VIZ_MENU_HELP, VIZ_MENU_FRAME, VIZ_MENU_VJ, VIZ_MENU_SETTINGS,
    VIZ_MENU_COUNT, VIZ_MENU_RECENT = 100, VIZ_MENU_EXAMPLE = 200,
};
_Static_assert(VIZ_MENU_COUNT <= 64, "viz_menu_state has a bit for each");
void viz_menu_make(void);
// The items that would do nothing now, and those that are on, as bits by their number.
void viz_menu_state(uint64_t off, uint64_t on);
void viz_menu_recent(const uint8_t *paths, size_t len);
void viz_menu_examples(const uint8_t *names, size_t len);
// What was picked since the last call, or 0. VIZ_MENU_RECENT is the first recent project and VIZ_MENU_EXAMPLE the first
// example, the next ones follow. On Linux the app draws its menus itself, and this gives what was typed in the output's
// window instead: VIZ_MENU_KEY with the key and its modifiers << 16, as `ui_host_abi.h` in Blood's `ui` numbers them.
enum { VIZ_MENU_KEY = 1 << 24 };
uint64_t viz_menu_take(void);

// How many frames in a row, up to the last finished one, had a cue and took too long to keep up.
uint64_t viz_cue_slow(void);
// The last frame's shape count, the area those shapes cover in screens, and its GPU passes. Area is what costs
// GPU time.
void viz_load(float *out, size_t cap);
// Drains GPU milliseconds per finished frame, up to `cap`; returns how many were written.
uint64_t viz_take_gpu_ms(float *out, size_t cap);
uint64_t viz_gpu_errors(void);
uint64_t viz_has_clients(void); // 1 or 0, and 2 where nobody can tell: Spout does not say who receives
uint64_t viz_thermal_state(void); // 0 nominal, 1 fair, 2 serious, 3 critical

// --- Agents ---
// The app: opens the socket agents reach it by, takes one question at a time, and answers it.
uint64_t viz_agent_open(void);
void viz_agent_close(void);
// Copies the question and returns its length, 0 when none waits. One longer than `cap` stays.
uint64_t viz_agent_take(uint8_t *out, size_t cap);
void viz_agent_answer(const uint8_t *text, size_t len);
// `livebeat mcp`: asks the open app and waits for its answer. 0 when it is not open.
uint64_t viz_agent_ask(const uint8_t *text, size_t len, uint8_t *out, size_t cap);
// The whole path of this program.
uint64_t viz_program(uint8_t *out, size_t cap);
uint64_t viz_enter_folder(const uint8_t *path, size_t path_len);

void viz_pump(uint32_t milliseconds);
// Main thread: lets the user pick a file, starting in `folder` unless that is empty. Blocks this
// thread only. Copies the path and returns its length, 0 when cancelled.
enum { VIZ_OPEN_PROJECT, VIZ_SAVE_PROJECT, VIZ_PICK_IMAGE, VIZ_PICK_VIDEO, VIZ_PICK_FOLDER, VIZ_PICK_SHADER, VIZ_PICK_MODEL, VIZ_PICK_FONT, VIZ_PICK_MOVES, VIZ_PICK_SOUND };
uint64_t viz_ask_file(uint32_t what, const uint8_t *title, size_t title_len, const uint8_t *folder, size_t folder_len, uint8_t *out, size_t cap);
// Main thread: a question over the app's window, with `more` in small below it. Returns 1 for yes, 2 for no and 0 for
// neither. `yes` and `no` name the buttons beside Cancel. Without `no` it can only be done or cancelled.
uint64_t viz_ask(const uint8_t *question, size_t question_len, const uint8_t *more, size_t more_len, const uint8_t *yes, size_t yes_len, const uint8_t *no, size_t no_len);
// Main thread: the trackpad pinch since the last call as [factor, x, y], in points from the window's
// top left. Returns 0 when there was none.
uint64_t viz_take_pinch(float *out, size_t cap);
// Main thread: shows a web address in the browser, or a folder in the system's own window for them.
void viz_show_link(const uint8_t *link, size_t len);
// The text on the system's clipboard, not on Linux. Reading returns its length and copies it only when it fits.
void viz_clipboard_write(const uint8_t *text, size_t len);
uint64_t viz_clipboard_read(uint8_t *out, size_t cap);
void viz_request_stop(void);
uint64_t viz_stop_requested(void);

// Copies the calling thread's last error and returns its full length.
uint64_t viz_last_error(uint8_t *out, size_t cap);

// Test receiver: attaches to the Syphon server `name` the way OBS does, listens for `seconds`,
// then writes the last frame to `png`. out = [frames, fps, longest gap ms, width, height].
uint64_t viz_probe(const uint8_t *name, size_t name_len, double seconds, const uint8_t *png,
                   size_t png_len, double *out, size_t out_len);

// The place of a body, UINT64_MAX when there is none: one of those made here, or read from a file. Window thread only.
uint64_t viz_body_make(uint32_t which);
// `moves` are files with movements for it, a path on each line.
uint64_t viz_model_load(const uint8_t *path, size_t path_len, const uint8_t *moves, size_t moves_len);
// The same for words in a font, letters with a depth. Lines are apart by a line break.
// `fine` cuts them into small triangles, to be deformed.
uint64_t viz_words_load(const uint8_t *font, size_t font_len, uint32_t style, const uint8_t *words, size_t words_len, uint32_t fine);
// The movements of a model, as lines of `clip`, its name and its seconds, `note` with what is missing, and `reach`, how
// far words go from their middle. Tabs between.
uint64_t viz_model_about(uint64_t place, uint8_t *out, size_t cap);
// Lets go of all whose bit is not set.
void viz_model_keep(uint64_t places);

// Places in `ViewSettings` of the shaders, counted in floats.
enum { PLACE_AT = 16, MATERIAL_AT = 24, LAMP_COUNT = 31, SHADOW_AT = 32, SHADOW_LAMP = 46, LAMPS = 48, MOST_LAMPS = 8, ROOM_FLOATS = LAMPS + MOST_LAMPS * 16 };
enum { SHADOW_SIZE = 2048 }; // also in the shaders
// Places in `SolidSettings` of the shaders, and what `second` of a VIZ_SOLID or VIZ_SHADE says besides.
enum { IS_TAKEN = 8, PIXEL_IN_POINTS, ARRANGED, IS_POSED, PART_AT, PAINTED = 24, AS_PICTURE, FACES_CAMERA, PART_OF_PICTURE, CAMERA_TURNS, DEFORM_AT = 32, IS_DEFORMED = 48, ALONG, WAY, ALL_LINES, OWN_TRIS, OTHER_FIRST, OTHER_TRIS, OTHER_BONES, STRETCH_AT, BODY_FLOATS = STRETCH_AT + 4, HAS_POSE = 32, IN_KNOB_COLOURS = 64, IS_PAINTED = 128, IS_PICTURE = 256, IS_LIT = 512, TO_CAMERA = 1024, DEFORMED = 2048, STRETCHED = 4096, SOME_PARTS = 8192 };
static inline void set_stretch(float *set, uint32_t second, const float *stretch) { for (int i = 0; i < 3; i++) set[STRETCH_AT + i] = second & STRETCHED ? stretch[i] : 1; }
// What a 3D picture adds to the settings of its body.
static inline void set_picture(float *set, uint32_t second, const float *view) {
    set[AS_PICTURE] = second & IS_PICTURE ? second & IS_LIT ? 2 : 1 : 0;
    set[FACES_CAMERA] = second & TO_CAMERA ? 1 : 0;
    // Its shadow is drawn from the light, but it still faces the camera.
    memcpy(set + CAMERA_TURNS, view + 3, 3 * sizeof(float));
}
// Places in `VizSkin` of surfaces.blood, and what the passes before a VIZ_SKIN are, newest first: where the body is, three
// with what a shader can use, and the pose.
enum { SKIN_HAS = 4, SKIN_LIGHT = 5, SKIN_COLOUR = 6, SKIN_GIVEN = 8, SKIN_PLACE = 28, SKIN_FLOATS = 32, SKIN_POSE = 32, MORE_FLOATS = 40 };
enum { SKIN_BINDING = 8 }; // of `VizSkin`; its picture is the next

// Whether what is behind a body shows through its material: some clearness, glass or a hologram.
static inline bool is_clear(const float *view) { return view[MATERIAL_AT + 3] > 0 || view[MATERIAL_AT + 5] == 2 || view[MATERIAL_AT + 5] == 4; }

// What the lamp of a VIZ_DARK sees: its settings, a square picture, and whether it is as far as the sun.
static inline void room_from_lamp(float *dark, const float *set, const float *more) {
    memset(dark, 0, ROOM_FLOATS * sizeof(float));
    memcpy(dark, set, 8 * sizeof(float));
    dark[13] = 1;
    dark[14] = more[5];
}

// Internal to native/.
// The canvas in points, `stage.WIDTH` and `stage.HEIGHT`. The output may have more pixels or fewer.
enum { CANVAS_WIDTH = 1920, CANVAS_HEIGHT = 1080 };
#ifdef __OBJC__
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
NSString *viz_string(const uint8_t *bytes, size_t len);
id<MTLDevice> viz_device(void);
// The output itself, nil without one.
NSString *viz_server_uuid(void);
// The corners of a body, three to a triangle.
typedef struct Model Model;
// A body on the graphics card. `model` is only there for those that bring more than corners.
@interface VizBody : NSObject
@property(nonatomic) id<MTLBuffer> corners;
@property(nonatomic) Model *model; // its own to free
@property(nonatomic) NSArray<id<MTLTexture>> *textures;
@end
VizBody *viz_body(uint32_t place);
id<MTLTexture> viz_make_texture(MTLPixelFormat format, NSUInteger width, NSUInteger height, MTLStorageMode storage, bool mips);
void viz_fill_mips(id<MTLTexture> texture);
// `largest` limits both sides; 0 does not. Leaves the reason in viz_last_error when it fails.
id<MTLTexture> viz_read_image(NSString *file, int largest);
// For that window: the last finished frame, which turns the copies on, and how to draw it.
id<MTLTexture> viz_screen_texture(void);
void viz_screen_stop_copies(void);
id<MTLRenderPipelineState> viz_show_pipeline(void);
// What a medium shows now. `held` must live until the GPU is done with it.
id<MTLTexture> viz_media_texture(int index, NSMutableArray *held);
bool viz_write_picture(id<MTLTexture> bgra, NSString *path, uint32_t width, bool bottom_first);
#endif
// Previews share nothing with other apps, hear nothing, and wait for pictures instead of skipping them.
bool viz_is_preview(void);
void viz_fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#ifdef __linux__
// Returns malloc'd SPIR-V, or NULL: of a GLSL fragment shader, or with an `entry` of that part of HLSL. `stage` is 'v',
// 'f' or 'c'. HLSL's registers become bindings: b as they are, the others from these on.
enum { VIZ_AT_SAMPLERS = 4, VIZ_AT_TEXTURES = 10, VIZ_AT_BUFFERS = 22 }; // glslang takes buffers of t and u for one kind
uint32_t *viz_spirv(const char *source, const char *entry, char stage, size_t *count);
#else
// Returns a malloc'd MSL, on Windows HLSL, string whose fragment function is `viz_fragment`, or NULL.
char *viz_translate(const char *glsl);
#endif
