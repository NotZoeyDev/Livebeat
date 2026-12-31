// Shared inside native/win/: the device, its one context and small helpers. The C ABI is ../viz.h.
#pragma once
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "../viz.h"
#include "../model.h"

#undef small // a type in the headers of remote calls
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define COUNT(list) (sizeof(list) / sizeof *(list))
// Lets go of a COM object and forgets it.
#define RELEASE(object) do { if (object) { IUnknown_Release((IUnknown *)(object)); (object) = NULL; } } while (0)

// A picture shaders can read. Its texture is only kept when something is copied into it.
typedef struct {
    ID3D11Texture2D *texture;
    ID3D11ShaderResourceView *view;
    ID3D11RenderTargetView *target;
    uint32_t width, height;
} Picture;

typedef struct {
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    // The context belongs to whoever holds this: the render thread for a frame, others for a moment.
    CRITICAL_SECTION context_lock;
    bool is_preview; // also while nothing is open, as on the Mac
} Win;
extern Win win;

void picture_free(Picture *p);
Picture picture_ref(const Picture *p); // the same picture, held once more
enum { FOR_SHADERS = 0, FOR_DRAWING = 1, WITH_MIPS = 2, FOR_OTHERS = 4 };
bool picture_make(Picture *p, DXGI_FORMAT format, uint32_t width, uint32_t height, uint32_t how, const void *pixels, uint32_t stride);
// The same pixels in `format`, which must belong to the same family.
bool picture_view(Picture *p, ID3D11Texture2D *texture, DXGI_FORMAT format);

// --- Text and files (files.c) ---
// Both return malloc'd text, NULL when it is broken.
wchar_t *wide(const uint8_t *text, size_t len);
char *narrow(const wchar_t *text);
// The whole path with `/`, as Blood code expects, and `~` as the user's folder. NULL and a reason when it is broken.
wchar_t *whole_path(const uint8_t *path, size_t len);
const wchar_t *file_name(const wchar_t *path);
const char *what_failed(HRESULT hr); // in words, until this thread asks again
size_t give_text(const char *text, uint8_t *out, size_t cap); // copies what fits, returns the whole length
// `largest` limits both sides and turns photos upright; 0 does neither.
bool read_image(const wchar_t *file, uint32_t largest, Picture *made);
bool write_picture(const uint8_t *bgra, uint32_t stride, uint32_t w, uint32_t h, const wchar_t *file, uint32_t width);
bool is_image_name(const wchar_t *name);

// --- Media (media.c) ---
bool media_picture(int index, Picture *held); // what a medium shows now, held for the caller
void media_receive(void); // render thread, with the context held: fetches new Spout pictures

// --- Models (mesh.c) ---
// The corners of a body, held for the caller, and how many there are.
typedef struct { LONG held; ID3D11Buffer *buffer; ID3D11ShaderResourceView *view; uint32_t corners; Model *model; Picture *textures; } Body; // `model` only for those that bring more than corners
Body *body_hold(uint32_t place); // NULL when there is none
void body_drop(Body *b);

// --- Renderer (engine.c) ---
const char *output_name(void); // what the Spout output is really called, empty without one
// The last finished frame for the output's window, as a handle for its own device; 0 while there is none.
// `serial` changes with every frame, `set` when the handles are new ones.
HANDLE screen_frame(uint32_t *place, uint64_t *serial);
void screen_stop_copies(void);
ID3DBlob *shader_compile(const char *source, size_t len, const char *entry, const char *target, char **why);
extern const char scene_hlsl[];
extern const size_t scene_hlsl_len;

// --- Sound (audio.c) ---
// Whether the input in use hears what an output plays, by its id.
bool heard_is(const wchar_t *id);
// The output called `name`, or the one Windows uses now without a name. The caller releases it, NULL when there is none.
struct IMMDevice *output_called(const char *name);

HWND app_window(void); // the app's own window, NULL without one
double seconds_now(void);
