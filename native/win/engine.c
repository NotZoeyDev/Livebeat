// Direct3D 11 renderer, frame clock and Spout output: the twin of ../mac/engine.m.
#include "win.h"

#include <avrt.h>
#include <d3dcompiler.h>
#include <float.h>
#include <math.h>
#include <process.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>

#include "spout.h"
#include "../ndi.h"

Win win = {.is_preview = true};
bool viz_is_preview(void) { return win.is_preview; }

__attribute__((constructor)) static void before_all(void) { InitializeCriticalSectionAndSpinCount(&win.context_lock, 4000); }

// --- Errors -------------------------------------------------------------------------------

static _Thread_local char last_error[4096];

void viz_fail(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    vsnprintf(last_error, sizeof last_error, fmt, args);
    va_end(args);
}

uint64_t viz_last_error(uint8_t *out, size_t cap) { return give_text(last_error, out, cap); }

// --- State --------------------------------------------------------------------------------

enum { OF_OUTPUT, OF_CUE, OF_ROOM, FOR_SCREEN, COPIES }; // the last one in full size
enum { PREVIEWS = 4, FRAMES_IN_FLIGHT = 3, GPU_SAMPLES = 4096, SOUND_WIDTH = 512, BLOOM_LEVELS = 6, GLOW_LEVELS = 4, PICTURE_LIFE = 1800, MAX_BANDS = 512, BAND_SEGMENTS = 48, SOLID_SAMPLES = 4 };
enum { SCENE_FORMAT = DXGI_FORMAT_R16G16B16A16_FLOAT, SCREEN_FORMAT = DXGI_FORMAT_B8G8R8A8_UNORM };
// The places in scene.hlsl.
enum { AT_SHAPES = 8, AT_LETTERS, AT_SHOWN, VIEWS, AT_OTHERS = VIEWS };
enum { SET_PLACE, MORE_PLACE, DRAW_PLACE, BONE_PLACE, PLACES };

static const float FRAME_BUDGET = 0.93f; // of the time a frame lasts

typedef enum { SHAPE_VERTEX, BAND_VERTEX, SCREEN_VERTEX, SPARK_VERTEX, SOLID_VERTEX, SKIN_VERTEX, VERTICES } Vertex;
static const char *const vertex_names[VERTICES] = {"shape_vertex", "band_vertex", "screen_vertex", "spark_vertex", "solid_vertex", "skin_vertex"};
// The effects by their pass, then those no pass names.
enum { SHAPE = VIZ_KINDS, SPARK, SOLID, CUTOUT, SHRINK, STRETCH, SHOW, FRAGMENTS };
static const char *const fragment_names[FRAGMENTS] = {
    [VIZ_TRAILS] = "trail_fragment", [VIZ_GLOW] = "glow_fragment", [VIZ_VIGNETTE] = "vignette_fragment", [VIZ_MASK] = "mask_fragment",
    [VIZ_FINISH] = "finish_fragment", [VIZ_BLEND] = "blend_fragment", [VIZ_COLOUR] = "colour_fragment",
    [VIZ_KALEIDOSCOPE] = "kaleidoscope_fragment", [VIZ_BLUR] = "blur_fragment", [VIZ_SPLIT] = "split_fragment",
    [VIZ_MIRROR] = "mirror_fragment", [VIZ_GLITCH] = "glitch_fragment", [VIZ_GRADIENT] = "gradient_fragment",
    [VIZ_TUNNEL] = "tunnel_fragment", [VIZ_PIXELATE] = "pixelate_fragment", [VIZ_HALFTONE] = "halftone_fragment",
    [VIZ_ASCII] = "ascii_fragment", [VIZ_EDGES] = "edges_fragment", [VIZ_POSTERIZE] = "posterize_fragment",
    [VIZ_RECOLOUR] = "recolour_fragment", [VIZ_WARP] = "warp_fragment", [VIZ_DISPLACE] = "displace_fragment",
    [VIZ_TILES] = "tiles_fragment", [VIZ_TV] = "tv_fragment", [VIZ_RAYS] = "rays_fragment", [VIZ_CUT] = "cut_fragment", [VIZ_FEEDBACK] = "feedback_fragment",
    [SHAPE] = "shape_fragment", [SPARK] = "spark_fragment", [SOLID] = "solid_fragment", [CUTOUT] = "cutout_fragment", [SHRINK] = "shrink_fragment",
    [STRETCH] = "stretch_fragment", [SHOW] = "show_fragment",
};

typedef struct {
    ID3D11Buffer *buffer;
    ID3D11UnorderedAccessView *moving;
    ID3D11ShaderResourceView *view;
} Cloud;

// One frame on its way through the GPU.
typedef struct {
    ID3D11Query *whole, *begin, *end, *done;
    bool busy, has_cue, copied[COPIES];
    uint32_t place; // of its copies
    int ndi; // its copy for NDI from 1, or 0
} Flight;

static struct {
    ID3D11VertexShader *vertices[VERTICES];
    ID3D11PixelShader *fragments[FRAGMENTS];
    ID3D11ComputeShader *stir;
    ID3D11BlendState *over; // premultiplied, so one state both covers and adds light
    ID3D11RasterizerState *both_sides;
    ID3D11DepthStencilState *no_depth, *nearest, *all; // which of the bodies in a pixel show: any, the nearest, or all in front of that
    ID3D11SamplerState *samplers[4]; // as numbered in scene.hlsl; the last one also serves shaders
    ID3D11Buffer *settings[PLACES], *uniforms;
    ID3D11Buffer *shapes;
    ID3D11ShaderResourceView *shapes_view;
    VizShape *checked; // the shapes of this frame, without broken ones
    uint32_t max_shapes, width, height;
    Picture pictures[VIZ_PICTURES]; // made when a pass first needs them
    uint32_t picture_used[VIZ_PICTURES]; // the last frame that did
    Picture bloom[BLOOM_LEVELS];
    Cloud clouds[VIZ_CLOUDS]; // particles, made when a node first has some
    Picture many; // the bodies before their edges are smoothed
    ID3D11DepthStencilView *many_depth;
    Picture skins[2]; // what shaders paint on the body that comes next: its colour and depth, and what it is made of
    ID3D11DepthStencilView *skin_depth;
    Picture shadow; // how far the light of a lamp gets, made when one first throws a shadow
    ID3D11DepthStencilView *shadow_depth;
    Picture low; // shaders at less than full size draw here first
    Picture sound[VIZ_EARS], target, black, clear, letters;
    Picture cue; // the scene being prepared, made when there first is one
    Picture room; // a 3D scene as someone looks around in it, the same
    SpoutEnd *sender;
    Flight flights[FRAMES_IN_FLIGHT];
    uint32_t frame; // render thread only, as is everything above once it is open
    uint64_t gpu_end;

    SRWLOCK lock; // guards everything below; taken after `win.context_lock`, never before
    ID3D11PixelShader *shaders[VIZ_SHADERS];
    char *shader_sources[VIZ_SHADERS];
    Picture images[VIZ_IMAGES];
    wchar_t *image_paths[VIZ_IMAGES];
    Picture previews[COPIES][PREVIEWS]; // drawn into
    ID3D11Texture2D *readable[COPIES][PREVIEWS]; // the same for the processor, for the app's window
    HANDLE handles[PREVIEWS]; // of those for the output's window
    uint32_t preview_shown[COPIES]; // finished last, PREVIEWS before the first
    uint64_t preview_serial[COPIES], preview_taken[COPIES];
    float gpu_ms[GPU_SAMPLES];
    size_t gpu_count;
    float shape_count, screens, pass_count;
    uint32_t cue_slow; // frames in a row with a cue that took the GPU too long
} viz;

static atomic_bool stop_requested;
static atomic_ullong gpu_errors;

double seconds_now(void) {
    static LARGE_INTEGER rate;
    LARGE_INTEGER now;
    if (!rate.QuadPart) QueryPerformanceFrequency(&rate);
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart / (double)rate.QuadPart;
}

// --- Pictures -----------------------------------------------------------------------------

void picture_free(Picture *p) {
    RELEASE(p->target);
    RELEASE(p->view);
    RELEASE(p->texture);
    *p = (Picture){0};
}

Picture picture_ref(const Picture *p) {
    if (p->texture) ID3D11Texture2D_AddRef(p->texture);
    if (p->view) ID3D11ShaderResourceView_AddRef(p->view);
    if (p->target) ID3D11RenderTargetView_AddRef(p->target);
    return *p;
}

bool picture_view(Picture *p, ID3D11Texture2D *texture, DXGI_FORMAT format) {
    D3D11_TEXTURE2D_DESC size;
    ID3D11Texture2D_GetDesc(texture, &size);
    D3D11_SHADER_RESOURCE_VIEW_DESC view = {.Format = format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D.MipLevels = (UINT)-1};
    *p = (Picture){.width = size.Width, .height = size.Height};
    if (FAILED(ID3D11Device_CreateShaderResourceView(win.device, (ID3D11Resource *)texture, &view, &p->view))) return false;
    ID3D11Texture2D_AddRef(texture);
    p->texture = texture;
    return true;
}

bool picture_make(Picture *p, DXGI_FORMAT format, uint32_t width, uint32_t height, uint32_t how, const void *pixels, uint32_t stride) {
    bool mips = how & WITH_MIPS;
    *p = (Picture){.width = width, .height = height};
    if (!win.device) return false;
    D3D11_TEXTURE2D_DESC wanted = {
        .Width = width, .Height = height, .MipLevels = mips ? 0 : 1, .ArraySize = 1, .Format = format, .SampleDesc.Count = 1,
        .BindFlags = D3D11_BIND_SHADER_RESOURCE | (how & (FOR_DRAWING | WITH_MIPS) ? D3D11_BIND_RENDER_TARGET : 0),
        .MiscFlags = (mips ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0) | (how & FOR_OTHERS ? D3D11_RESOURCE_MISC_SHARED : 0),
    };
    D3D11_SUBRESOURCE_DATA given = {.pSysMem = pixels, .SysMemPitch = stride};
    bool ok = SUCCEEDED(ID3D11Device_CreateTexture2D(win.device, &wanted, pixels && !mips ? &given : NULL, &p->texture))
           && SUCCEEDED(ID3D11Device_CreateShaderResourceView(win.device, (ID3D11Resource *)p->texture, NULL, &p->view))
           && (!(how & FOR_DRAWING) || SUCCEEDED(ID3D11Device_CreateRenderTargetView(win.device, (ID3D11Resource *)p->texture, NULL, &p->target)));
    if (!ok) {
        picture_free(p);
        return false;
    }
    if (pixels && mips) {
        EnterCriticalSection(&win.context_lock);
        ID3D11DeviceContext_UpdateSubresource(win.context, (ID3D11Resource *)p->texture, 0, NULL, pixels, stride, 0);
        ID3D11DeviceContext_GenerateMips(win.context, p->view);
        LeaveCriticalSection(&win.context_lock);
    }
    return true;
}

// Printable ASCII from `!` in one row of cells, white on black. A cell is two letters wide with the letter in its
// middle, so wide ones never show up beside their neighbours. The Mac draws these with Menlo, and this font is what
// Menlo was made from: the same widths and nearly the same letters.
static bool make_letters(void) {
    enum { FIRST = 33, LETTERS = 94, SIZE = 128 };
    static const uint8_t font_file[] = {
#embed "DejaVuSansMono-Bold.ttf"
    };
    const uint32_t width = (uint32_t)ceil(2.0 * SIZE * 0.602 * LETTERS); // stage.GLYPH_ADVANCE
    uint8_t *pixels = calloc(width, SIZE);
    DWORD fonts = 0;
    HANDLE added = AddFontMemResourceEx((void *)font_file, sizeof font_file, NULL, &fonts);
    HDC dc = CreateCompatibleDC(NULL);
    HFONT font = CreateFontW(-(int)lround(SIZE * 0.98), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, FIXED_PITCH, L"DejaVu Sans Mono");
    HGDIOBJ before = SelectObject(dc, font);
    const MAT2 upright = {.eM11.value = 1, .eM22.value = 1};
    const int baseline = SIZE - (int)lround(SIZE * 0.24);
    bool ok = pixels && added && dc && font;
    for (int i = 0; ok && i < LETTERS; i++) {
        GLYPHMETRICS size;
        DWORD bytes = GetGlyphOutlineW(dc, FIRST + i, GGO_GRAY8_BITMAP, &size, 0, NULL, &upright);
        uint8_t *glyph = bytes != GDI_ERROR && bytes > 0 ? malloc(bytes) : NULL;
        ok = glyph && GetGlyphOutlineW(dc, FIRST + i, GGO_GRAY8_BITMAP, &size, bytes, glyph, &upright) != GDI_ERROR;
        const int left = (int)lround((i + 0.25) * width / LETTERS) + size.gmptGlyphOrigin.x, top = baseline - size.gmptGlyphOrigin.y;
        const uint32_t stride = (size.gmBlackBoxX + 3) & ~3u;
        for (uint32_t y = 0; ok && y < size.gmBlackBoxY; y++) {
            for (uint32_t x = 0; x < size.gmBlackBoxX; x++) {
                const int to_x = left + (int)x, to_y = top + (int)y;
                if (to_x >= 0 && to_x < (int)width && to_y >= 0 && to_y < SIZE) pixels[(uint32_t)to_y * width + (uint32_t)to_x] = (uint8_t)(glyph[y * stride + x] * 255 / 64); // 65 levels
            }
        }
        free(glyph);
    }
    SelectObject(dc, before);
    DeleteObject(font);
    DeleteDC(dc);
    if (added) RemoveFontMemResourceEx(added);
    ok = ok && picture_make(&viz.letters, DXGI_FORMAT_R8_UNORM, width, SIZE, WITH_MIPS, pixels, width);
    free(pixels);
    return ok;
}

// --- Shaders ------------------------------------------------------------------------------

const char scene_hlsl[] = {
#embed "scene.hlsl"
};
const size_t scene_hlsl_len = sizeof scene_hlsl;

static ID3DBlob *compile(const char *source, size_t len, const char *entry, const char *target, UINT flags, char **why) {
    ID3DBlob *code = NULL, *said = NULL;
    HRESULT hr = D3DCompile(source, len, NULL, NULL, NULL, entry, target, flags, 0, &code, &said);
    if (FAILED(hr)) {
        RELEASE(code);
        if (why) {
            free(*why);
            *why = _strdup(said ? (const char *)ID3D10Blob_GetBufferPointer(said) : what_failed(hr));
        }
    }
    RELEASE(said);
    return code;
}

ID3DBlob *shader_compile(const char *source, size_t len, const char *entry, const char *target, char **why) {
    return compile(source, len, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, why);
}

typedef struct { const char *entry, *target; ID3DBlob *code; char *why; } Build;

static void CALLBACK build_one(PTP_CALLBACK_INSTANCE instance, void *context) {
    Build *b = context;
    b->code = shader_compile(scene_hlsl, scene_hlsl_len, b->entry, b->target, &b->why);
}

// Compiles all of scene.hlsl, on every core at once as each entry takes a tenth of a second.
static bool make_shaders(void) {
    Build builds[VERTICES + FRAGMENTS + 1] = {0};
    size_t count = 0;
    for (int i = 0; i < VERTICES; i++) builds[count++] = (Build){vertex_names[i], "vs_5_0"};
    for (int i = 0; i < FRAGMENTS; i++) if (fragment_names[i]) builds[count++] = (Build){fragment_names[i], "ps_5_0"};
    builds[count++] = (Build){"stir", "cs_5_0"};

    TP_CALLBACK_ENVIRON with;
    InitializeThreadpoolEnvironment(&with);
    PTP_CLEANUP_GROUP group = CreateThreadpoolCleanupGroup();
    SetThreadpoolCallbackCleanupGroup(&with, group, NULL);
    for (size_t i = 0; i < count; i++) if (!TrySubmitThreadpoolCallback(build_one, &builds[i], &with)) build_one(NULL, &builds[i]);
    CloseThreadpoolCleanupGroupMembers(group, FALSE, NULL);
    CloseThreadpoolCleanupGroup(group);

    bool ok = true;
    size_t at = 0;
    for (size_t i = 0; i < count; i++) {
        if (ok && !builds[i].code) {
            viz_fail("scene shaders: %s: %s", builds[i].entry, builds[i].why ? builds[i].why : "unknown");
            ok = false;
        }
    }
    #define CODE(i) ID3D10Blob_GetBufferPointer(builds[i].code)
    #define LENGTH(i) ID3D10Blob_GetBufferSize(builds[i].code)
    HRESULT hr = S_OK;
    for (int i = 0; ok && i < VERTICES; i++, at++) if (SUCCEEDED(hr)) hr = ID3D11Device_CreateVertexShader(win.device, CODE(at), LENGTH(at), NULL, &viz.vertices[i]);
    for (int i = 0; ok && i < FRAGMENTS; i++) {
        if (!fragment_names[i]) continue;
        if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(win.device, CODE(at), LENGTH(at), NULL, &viz.fragments[i]);
        at++;
    }
    if (ok && SUCCEEDED(hr)) hr = ID3D11Device_CreateComputeShader(win.device, CODE(at), LENGTH(at), NULL, &viz.stir);
    #undef CODE
    #undef LENGTH
    if (FAILED(hr)) viz_fail("scene shaders: %s", what_failed(hr));
    for (size_t i = 0; i < count; i++) {
        RELEASE(builds[i].code);
        free(builds[i].why);
    }
    return ok && SUCCEEDED(hr);
}

// Shaders read pictures without mips, as on the Mac. Direct3D would also refuse a plain `Sample` in many loops.
static char *without_mips(const char *hlsl) {
    size_t len = strlen(hlsl), calls = 0;
    for (const char *at = hlsl; (at = strstr(at, ".Sample(")); at++) calls++;
    char *made = malloc(len + calls * 10 + 1), *to = made;
    if (!made) return NULL;
    int depth = 0, ends[64], open = 0; // the brackets the calls we are in close with
    while (*hlsl) {
        if (strncmp(hlsl, ".Sample(", 8) == 0 && open < 64) {
            memcpy(to, ".SampleLevel(", 13);
            to += 13;
            hlsl += 8;
            ends[open++] = ++depth;
            continue;
        }
        if (*hlsl == '(') depth++;
        if (*hlsl == ')') {
            if (open > 0 && ends[open - 1] == depth) {
                memcpy(to, ", 0.0", 5);
                to += 5;
                open--;
            }
            depth--;
        }
        *to++ = *hlsl++;
    }
    *to = 0;
    return made;
}

// Direct3D puts any vertices before a pixel shader, so one for a body is no different here.
uint64_t viz_shader_load(const uint8_t *glsl, size_t glsl_len, uint32_t on_body) {
    (void)on_body;
    // Only the window thread loads shaders.
    uint64_t place = UINT64_MAX;
    for (int i = VIZ_SHADERS - 1; i >= 0; i--) {
        const char *known = viz.shader_sources[i];
        if (known && strlen(known) == glsl_len && memcmp(known, glsl, glsl_len) == 0) return (uint64_t)i;
        if (!known) place = (uint64_t)i;
    }
    if (place == UINT64_MAX) {
        viz_fail("%d shaders are loaded already; remove one first", VIZ_SHADERS);
        return UINT64_MAX;
    }
    char *source = malloc(glsl_len + 1);
    if (!source) {
        viz_fail("out of memory");
        return UINT64_MAX;
    }
    memcpy(source, glsl, glsl_len);
    source[glsl_len] = 0;
    if (!win.device) viz_fail("no Direct3D device");
    char *translated = win.device ? viz_translate(source) : NULL, *hlsl = translated ? without_mips(translated) : NULL, *why = NULL;
    free(translated);
    ID3D11PixelShader *shader = NULL;
    if (hlsl) {
        const char *entry = strstr(hlsl, "viz_fragment(") ? "viz_fragment" : "main";
        ID3DBlob *code = compile(hlsl, strlen(hlsl), entry, "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL1, &why);
        // The optimiser gives up on some long loops that work well without it.
        if (!code) code = compile(hlsl, strlen(hlsl), entry, "ps_5_0", D3DCOMPILE_SKIP_OPTIMIZATION, &why);
        HRESULT hr = code ? ID3D11Device_CreatePixelShader(win.device, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL, &shader) : S_OK;
        if (!code) viz_fail("Direct3D: %s", why ? why : "unknown");
        else if (FAILED(hr)) viz_fail("Direct3D: %s", what_failed(hr));
        RELEASE(code);
    }
    free(why);
    free(hlsl);
    if (!shader) {
        free(source);
        return UINT64_MAX;
    }
    AcquireSRWLockExclusive(&viz.lock);
    viz.shaders[place] = shader;
    viz.shader_sources[place] = source;
    ReleaseSRWLockExclusive(&viz.lock);
    return place;
}

void viz_shader_keep(uint64_t places) {
    AcquireSRWLockExclusive(&viz.lock);
    for (int i = 0; i < VIZ_SHADERS; i++) {
        if (places >> i & 1) continue;
        RELEASE(viz.shaders[i]);
        free(viz.shader_sources[i]);
        viz.shader_sources[i] = NULL;
    }
    ReleaseSRWLockExclusive(&viz.lock);
}

// --- Lifecycle ----------------------------------------------------------------------------

// The fastest card there is, and the processor when there is none.
static HRESULT make_device(void) {
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    const UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    IDXGIFactory6 *factory = NULL;
    IDXGIAdapter1 *adapter = NULL;
    if (SUCCEEDED(CreateDXGIFactory1(&IID_IDXGIFactory6, (void **)&factory))) {
        IDXGIFactory6_EnumAdapterByGpuPreference(factory, 0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, &IID_IDXGIAdapter1, (void **)&adapter);
    }
    HRESULT hr = E_FAIL;
    // Decoding videos on the card needs the second flag, which few cards lack.
    if (adapter) hr = D3D11CreateDevice((IDXGIAdapter *)adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, flags | D3D11_CREATE_DEVICE_VIDEO_SUPPORT, levels, COUNT(levels), D3D11_SDK_VERSION, &win.device, NULL, &win.context);
    if (FAILED(hr)) hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, flags, levels, COUNT(levels), D3D11_SDK_VERSION, &win.device, NULL, &win.context);
    if (FAILED(hr)) hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, flags, levels, COUNT(levels), D3D11_SDK_VERSION, &win.device, NULL, &win.context);
    RELEASE(adapter);
    RELEASE(factory);
    if (FAILED(hr)) return hr;
    // Media Foundation decodes with this device on threads of its own.
    ID3D11Multithread *threads = NULL;
    hr = ID3D11DeviceContext_QueryInterface(win.context, &IID_ID3D11Multithread, (void **)&threads);
    if (SUCCEEDED(hr)) ID3D11Multithread_SetMultithreadProtected(threads, TRUE);
    RELEASE(threads);
    return hr;
}

static ID3D11Buffer *make_buffer(uint32_t bytes, uint32_t stride, UINT bind, D3D11_USAGE usage) {
    D3D11_BUFFER_DESC wanted = {
        .ByteWidth = bytes, .Usage = usage, .BindFlags = bind, .StructureByteStride = stride,
        .CPUAccessFlags = usage == D3D11_USAGE_DYNAMIC ? D3D11_CPU_ACCESS_WRITE : 0,
        .MiscFlags = stride ? D3D11_RESOURCE_MISC_BUFFER_STRUCTURED : 0,
    };
    ID3D11Buffer *made = NULL;
    ID3D11Device_CreateBuffer(win.device, &wanted, NULL, &made);
    return made;
}

static bool make_states(void) {
    HRESULT hr = S_OK;
    D3D11_BLEND_DESC blend = {.RenderTarget[0] = {
        .BlendEnable = TRUE, .SrcBlend = D3D11_BLEND_ONE, .SrcBlendAlpha = D3D11_BLEND_ONE, .DestBlend = D3D11_BLEND_INV_SRC_ALPHA, .DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA,
        .BlendOp = D3D11_BLEND_OP_ADD, .BlendOpAlpha = D3D11_BLEND_OP_ADD, .RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL}};
    hr |= ID3D11Device_CreateBlendState(win.device, &blend, &viz.over);
    D3D11_RASTERIZER_DESC sides = {.FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE, .MultisampleEnable = TRUE};
    hr |= ID3D11Device_CreateRasterizerState(win.device, &sides, &viz.both_sides);
    D3D11_DEPTH_STENCIL_DESC depth = {.DepthFunc = D3D11_COMPARISON_ALWAYS};
    hr |= ID3D11Device_CreateDepthStencilState(win.device, &depth, &viz.no_depth);
    depth.DepthEnable = TRUE;
    depth.DepthFunc = D3D11_COMPARISON_LESS;
    hr |= ID3D11Device_CreateDepthStencilState(win.device, &depth, &viz.all);
    depth.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    hr |= ID3D11Device_CreateDepthStencilState(win.device, &depth, &viz.nearest);
    const D3D11_TEXTURE_ADDRESS_MODE outside[4] = {D3D11_TEXTURE_ADDRESS_BORDER, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_MIRROR, D3D11_TEXTURE_ADDRESS_WRAP};
    for (int i = 0; i < 4; i++) {
        D3D11_SAMPLER_DESC sampler = {
            .Filter = i == 0 ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT,
            .AddressU = outside[i], .AddressV = outside[i], .AddressW = outside[i], .ComparisonFunc = D3D11_COMPARISON_NEVER, .MaxLOD = D3D11_FLOAT32_MAX,
        };
        hr |= ID3D11Device_CreateSamplerState(win.device, &sampler, &viz.samplers[i]);
    }
    for (int i = 0; i < FRAMES_IN_FLIGHT; i++) {
        hr |= ID3D11Device_CreateQuery(win.device, &(D3D11_QUERY_DESC){D3D11_QUERY_TIMESTAMP_DISJOINT}, &viz.flights[i].whole);
        hr |= ID3D11Device_CreateQuery(win.device, &(D3D11_QUERY_DESC){D3D11_QUERY_TIMESTAMP}, &viz.flights[i].begin);
        hr |= ID3D11Device_CreateQuery(win.device, &(D3D11_QUERY_DESC){D3D11_QUERY_TIMESTAMP}, &viz.flights[i].end);
        hr |= ID3D11Device_CreateQuery(win.device, &(D3D11_QUERY_DESC){D3D11_QUERY_EVENT}, &viz.flights[i].done);
    }
    return SUCCEEDED(hr);
}

static bool make_resources(const char *name, uint32_t width, uint32_t height) {
    HRESULT hr = make_device();
    if (FAILED(hr)) {
        viz_fail("no Direct3D 11 device: %s", what_failed(hr));
        return false;
    }
    if (!make_shaders()) return false;
    if (!make_states()) {
        viz_fail("Direct3D 11 could not be set up");
        return false;
    }
    bool ok = true;
    // These go by the canvas and not by the output's size, so light spreads as far in any.
    for (int i = 0; i < BLOOM_LEVELS; i++) ok = ok && picture_make(&viz.bloom[i], SCENE_FORMAT, CANVAS_WIDTH >> (i + 1), CANVAS_HEIGHT >> (i + 1), FOR_DRAWING, NULL, 0);
    for (int i = 0; i < PLACES; i++) ok = ok && (viz.settings[i] = make_buffer((i == BONE_PLACE ? ALL_BONES * BONE_FLOATS : ROOM_FLOATS) * sizeof(float), 0, D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DYNAMIC));
    ok = ok && (viz.uniforms = make_buffer(sizeof(VizFrame), 0, D3D11_BIND_CONSTANT_BUFFER, D3D11_USAGE_DYNAMIC));
    ok = ok && (viz.shapes = make_buffer(viz.max_shapes * sizeof(VizShape), sizeof(VizShape), D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DYNAMIC));
    ok = ok && SUCCEEDED(ID3D11Device_CreateShaderResourceView(win.device, (ID3D11Resource *)viz.shapes, NULL, &viz.shapes_view));
    ok = ok && (viz.checked = malloc(viz.max_shapes * sizeof(VizShape)));
    for (int e = 0; e < VIZ_EARS; e++) ok = ok && picture_make(&viz.sound[e], DXGI_FORMAT_R8_UNORM, SOUND_WIDTH, 2, FOR_SHADERS, NULL, 0);
    ok = ok && picture_make(&viz.target, SCREEN_FORMAT, width, height, FOR_DRAWING, NULL, 0);
    ok = ok && picture_make(&viz.black, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 1, FOR_SHADERS, (const uint8_t[4]){0, 0, 0, 255}, 4);
    ok = ok && picture_make(&viz.clear, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 1, FOR_SHADERS, (const uint8_t[4]){0}, 4);
    if (!ok) {
        viz_fail("not enough GPU memory for %ux%u", width, height);
        return false;
    }
    if (!make_letters()) {
        viz_fail("could not draw the letters");
        return false;
    }
    if (name[0] && !(viz.sender = spout_sender(win.device, name))) {
        viz_fail("could not start the Spout sender \"%s\"", name);
        return false;
    }
    return true;
}

static BOOL WINAPI on_signal(DWORD what) {
    viz_request_stop();
    // Windows ends the program when this returns after its window was closed, so give the show time to end by itself.
    if (what != CTRL_C_EVENT && what != CTRL_BREAK_EVENT) Sleep(5000);
    return TRUE;
}

uint64_t viz_open(const uint8_t *name, size_t name_len, uint32_t width, uint32_t height, uint32_t max_shapes) {
    if (win.device) {
        viz_fail("the output is already open");
        return 0;
    }
    char title[256]; // what Spout has room for
    if (name_len >= sizeof title) {
        viz_fail("the Spout name is too long");
        return 0;
    }
    memcpy(title, name, name_len);
    title[name_len] = 0;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    win.is_preview = name_len == 0;
    viz.max_shapes = max_shapes;
    viz.width = width;
    viz.height = height;
    for (int i = 0; i < COPIES; i++) viz.preview_shown[i] = PREVIEWS;
    if (!make_resources(title, width, height)) {
        viz_close();
        return 0;
    }
    // Keeps Windows from slowing the show down or going to sleep while its window is hidden.
    PROCESS_POWER_THROTTLING_STATE full = {
        .Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION,
        .ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION,
    };
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &full, sizeof full);
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
    SetConsoleCtrlHandler(on_signal, TRUE);
    return 1;
}

uint64_t viz_resize(uint32_t width, uint32_t height) {
    EnterCriticalSection(&win.context_lock);
    Picture target;
    const bool ok = picture_make(&target, SCREEN_FORMAT, width, height, FOR_DRAWING, NULL, 0);
    if (ok) {
        picture_free(&viz.target);
        viz.target = target;
        viz.width = width;
        viz.height = height;
        // The rest is made again when a frame needs it.
        for (int i = 0; i < VIZ_PICTURES; i++) picture_free(&viz.pictures[i]);
        picture_free(&viz.many);
        RELEASE(viz.many_depth);
        picture_free(&viz.low);
        picture_free(&viz.cue);
        picture_free(&viz.room);
    }
    LeaveCriticalSection(&win.context_lock);
    return ok;
}

static bool collect(void);

// --- NDI output ---------------------------------------------------------------------------

// Copies of the output for the processor: one is sent, one waits, and the others are on their way through the GPU. Only
// the one who holds the context may open and close them, so one that was sent is only marked, and closed with the next frame.
enum { NDI_COPIES = 5 };
enum { NDI_FREE, NDI_TAKEN, NDI_SENT };
static struct { ID3D11Texture2D *texture; uint32_t width, height; atomic_int state; } ndi_copies[NDI_COPIES];

static void ndi_done(void *context) { atomic_store(&ndi_copies[(uintptr_t)context].state, NDI_SENT); }

static void copy_for_ndi(Flight *flight) {
    flight->ndi = 0;
    for (int i = 0; i < NDI_COPIES; i++) {
        if (atomic_load(&ndi_copies[i].state) != NDI_SENT) continue;
        ID3D11DeviceContext_Unmap(win.context, (ID3D11Resource *)ndi_copies[i].texture, 0);
        atomic_store(&ndi_copies[i].state, NDI_FREE);
    }
    int at = 0;
    while (at < NDI_COPIES && atomic_load(&ndi_copies[at].state) != NDI_FREE) at++;
    if (!ndi_wants() || at == NDI_COPIES) return; // or sending takes longer than drawing, and this frame is left out
    if (!ndi_copies[at].texture || ndi_copies[at].width != viz.width || ndi_copies[at].height != viz.height) {
        RELEASE(ndi_copies[at].texture);
        const D3D11_TEXTURE2D_DESC wanted = {.Width = viz.width, .Height = viz.height, .MipLevels = 1, .ArraySize = 1, .Format = SCREEN_FORMAT, .SampleDesc.Count = 1, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
        if (FAILED(ID3D11Device_CreateTexture2D(win.device, &wanted, NULL, &ndi_copies[at].texture))) return;
        ndi_copies[at].width = viz.width;
        ndi_copies[at].height = viz.height;
    }
    ID3D11DeviceContext_CopyResource(win.context, (ID3D11Resource *)ndi_copies[at].texture, (ID3D11Resource *)viz.target.texture);
    atomic_store(&ndi_copies[at].state, NDI_TAKEN);
    flight->ndi = at + 1;
}

// The GPU is done with the frame.
static void give_to_ndi(Flight *flight, uint32_t fps) {
    if (!flight->ndi) return;
    const int at = flight->ndi - 1;
    flight->ndi = 0;
    D3D11_MAPPED_SUBRESOURCE from;
    if (FAILED(ID3D11DeviceContext_Map(win.context, (ID3D11Resource *)ndi_copies[at].texture, 0, D3D11_MAP_READ, 0, &from))) {
        atomic_store(&ndi_copies[at].state, NDI_FREE);
        return;
    }
    ndi_give((NdiFrame){.pixels = from.pData, .stride = from.RowPitch, .width = ndi_copies[at].width, .height = ndi_copies[at].height, .fps = fps, .done = ndi_done, .context = (void *)(uintptr_t)at});
}

// With the context held, once nothing is on its way any more.
static void close_ndi(void) {
    ndi_stop();
    for (int i = 0; i < NDI_COPIES; i++) {
        if (atomic_load(&ndi_copies[i].state) == NDI_SENT) ID3D11DeviceContext_Unmap(win.context, (ID3D11Resource *)ndi_copies[i].texture, 0);
        atomic_store(&ndi_copies[i].state, NDI_FREE);
        RELEASE(ndi_copies[i].texture);
    }
}

void viz_close(void) {
    viz_screen_show(0);
    if (win.device) {
        // Nothing may still be on its way when its memory goes.
        for (double until = seconds_now() + 3.0; seconds_now() < until;) {
            EnterCriticalSection(&win.context_lock);
            ID3D11DeviceContext_Flush(win.context);
            bool done = collect();
            LeaveCriticalSection(&win.context_lock);
            if (done) break;
            Sleep(1);
        }
    }
    viz_media_keep(0);
    viz_image_keep(0);
    viz_shader_keep(0);
    viz_model_keep(0);
    if (!win.device) return;
    SetConsoleCtrlHandler(on_signal, FALSE);
    SetThreadExecutionState(ES_CONTINUOUS);
    EnterCriticalSection(&win.context_lock);
    close_ndi();
    spout_sender_close(viz.sender);
    viz.sender = NULL;
    screen_stop_copies();
    for (int which = 0; which < FOR_SCREEN; which++) {
        for (int i = 0; i < PREVIEWS; i++) {
            picture_free(&viz.previews[which][i]);
            RELEASE(viz.readable[which][i]);
        }
    }
    for (int i = 0; i < VERTICES; i++) RELEASE(viz.vertices[i]);
    for (int i = 0; i < FRAGMENTS; i++) RELEASE(viz.fragments[i]);
    RELEASE(viz.stir);
    RELEASE(viz.over);
    RELEASE(viz.both_sides);
    RELEASE(viz.no_depth);
    RELEASE(viz.nearest);
    RELEASE(viz.all);
    for (int i = 0; i < 4; i++) RELEASE(viz.samplers[i]);
    for (int i = 0; i < PLACES; i++) RELEASE(viz.settings[i]);
    RELEASE(viz.uniforms);
    RELEASE(viz.shapes_view);
    RELEASE(viz.shapes);
    free(viz.checked);
    viz.checked = NULL;
    for (int i = 0; i < VIZ_PICTURES; i++) picture_free(&viz.pictures[i]);
    for (int i = 0; i < BLOOM_LEVELS; i++) picture_free(&viz.bloom[i]);
    for (int i = 0; i < VIZ_CLOUDS; i++) {
        RELEASE(viz.clouds[i].moving);
        RELEASE(viz.clouds[i].view);
        RELEASE(viz.clouds[i].buffer);
    }
    picture_free(&viz.many);
    RELEASE(viz.many_depth);
    for (int i = 0; i < 2; i++) picture_free(&viz.skins[i]);
    RELEASE(viz.skin_depth);
    picture_free(&viz.shadow);
    RELEASE(viz.shadow_depth);
    Picture *rest[] = {&viz.low, &viz.target, &viz.black, &viz.clear, &viz.letters, &viz.cue, &viz.room};
    for (size_t i = 0; i < COUNT(rest); i++) picture_free(rest[i]);
    for (int e = 0; e < VIZ_EARS; e++) picture_free(&viz.sound[e]);
    for (int i = 0; i < FRAMES_IN_FLIGHT; i++) {
        RELEASE(viz.flights[i].whole);
        RELEASE(viz.flights[i].begin);
        RELEASE(viz.flights[i].end);
        RELEASE(viz.flights[i].done);
        viz.flights[i] = (Flight){0};
    }
    ID3D11DeviceContext_ClearState(win.context);
    ID3D11DeviceContext_Flush(win.context);
    RELEASE(win.context);
    RELEASE(win.device);
    win.is_preview = true;
    LeaveCriticalSection(&win.context_lock);
}

const char *output_name(void) { return viz.sender ? spout_name(viz.sender) : ""; }

// --- Images -------------------------------------------------------------------------------

float viz_image_aspect(uint64_t slot) {
    AcquireSRWLockShared(&viz.lock);
    float aspect = slot < VIZ_IMAGES && viz.images[slot].view ? (float)viz.images[slot].height / (float)viz.images[slot].width : 1.0f;
    ReleaseSRWLockShared(&viz.lock);
    return aspect;
}

uint64_t viz_image_load(const uint8_t *path, size_t path_len) {
    if (path_len == 0) {
        viz_fail("no file chosen");
        return UINT64_MAX;
    }
    wchar_t *file = whole_path(path, path_len);
    if (!file) return UINT64_MAX;
    // Only the window thread loads images, so a free slot stays free until it is filled below.
    uint64_t slot = UINT64_MAX;
    for (int i = VIZ_IMAGES - 1; i >= 0; i--) {
        if (viz.image_paths[i] && _wcsicmp(viz.image_paths[i], file) == 0) {
            free(file);
            return (uint64_t)i;
        }
        if (!viz.image_paths[i]) slot = (uint64_t)i;
    }
    Picture made;
    if (slot == UINT64_MAX) viz_fail("%d images are loaded already; remove one first", VIZ_IMAGES);
    if (slot == UINT64_MAX || !read_image(file, 0, &made)) {
        free(file);
        return UINT64_MAX;
    }
    AcquireSRWLockExclusive(&viz.lock);
    viz.images[slot] = made;
    viz.image_paths[slot] = file;
    ReleaseSRWLockExclusive(&viz.lock);
    return slot;
}

uint64_t viz_image_put(const char *key, const uint8_t *rgba, uint32_t width, uint32_t height) {
    wchar_t *name = wide((const uint8_t *)key, strlen(key));
    uint64_t slot = UINT64_MAX;
    for (int i = VIZ_IMAGES - 1; name && i >= 0; i--) {
        if (viz.image_paths[i] && wcscmp(viz.image_paths[i], name) == 0) {
            free(name);
            return (uint64_t)i;
        }
        if (!viz.image_paths[i]) slot = (uint64_t)i;
    }
    Picture made;
    if (rgba && slot == UINT64_MAX) viz_fail("%d images are loaded already; remove one first", VIZ_IMAGES);
    const bool ok = name && rgba && slot != UINT64_MAX && picture_make(&made, DXGI_FORMAT_R8G8B8A8_UNORM, width, height, WITH_MIPS, rgba, width * 4);
    if (!ok) {
        if (rgba && slot != UINT64_MAX) viz_fail("there is no memory for the letters");
        free(name);
        return UINT64_MAX;
    }
    AcquireSRWLockExclusive(&viz.lock);
    viz.images[slot] = made;
    viz.image_paths[slot] = name;
    ReleaseSRWLockExclusive(&viz.lock);
    return slot;
}

void viz_image_keep(uint64_t slots) {
    AcquireSRWLockExclusive(&viz.lock);
    for (int i = 0; i < VIZ_IMAGES; i++) {
        if (slots >> i & 1) continue;
        // A frame being drawn holds on to the picture itself.
        picture_free(&viz.images[i]);
        free(viz.image_paths[i]);
        viz.image_paths[i] = NULL;
    }
    ReleaseSRWLockExclusive(&viz.lock);
}

// --- Clock --------------------------------------------------------------------------------

static struct {
    HANDLE timer;
    LARGE_INTEGER rate, start;
    uint64_t tick;
    uint32_t fps;
} frame_clock = {.fps = 60}; // for pictures drawn without it

void viz_clock_start(uint32_t fps) {
    if (!frame_clock.timer) frame_clock.timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!frame_clock.timer) frame_clock.timer = CreateWaitableTimerW(NULL, FALSE, NULL); // Windows before 10 1803
    QueryPerformanceFrequency(&frame_clock.rate);
    frame_clock.fps = fps;
    frame_clock.tick = 0;
    // Audio-style scheduling: this thread needs a little time soon after each deadline.
    static _Thread_local HANDLE kept;
    DWORD task = 0;
    if (!kept) kept = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    SetThreadDescription(GetCurrentThread(), L"livebeat render");
    QueryPerformanceCounter(&frame_clock.start);
}

uint64_t viz_clock_wait(void) {
    if (atomic_load(&stop_requested)) return VIZ_CLOCK_STOPPED;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    // Each deadline comes from the start time, so rounding never accumulates into drift.
    const uint64_t rate = (uint64_t)frame_clock.rate.QuadPart, passed = (uint64_t)(now.QuadPart - frame_clock.start.QuadPart);
    const uint64_t due = passed / rate * frame_clock.fps + passed % rate * frame_clock.fps / rate;
    const uint64_t next = due > frame_clock.tick ? due : frame_clock.tick + 1;
    frame_clock.tick = next;
    const uint64_t deadline = next / frame_clock.fps * rate + next % frame_clock.fps * rate / frame_clock.fps;
    if (deadline > passed) {
        LARGE_INTEGER wait = {.QuadPart = -(LONGLONG)((deadline - passed) * 10000000 / rate)};
        if (SetWaitableTimer(frame_clock.timer, &wait, 0, NULL, NULL, FALSE)) WaitForSingleObject(frame_clock.timer, 1000);
    }
    return atomic_load(&stop_requested) ? VIZ_CLOCK_STOPPED : next;
}

// --- Frame --------------------------------------------------------------------------------

// Looks which frames the GPU has finished, with the context held. True when none is left.
static bool collect(void) {
    bool all_done = true;
    // Oldest first, as each one's time starts where the last ended.
    for (uint32_t n = 0; n < FRAMES_IN_FLIGHT; n++) {
        Flight *f = &viz.flights[(viz.frame + n) % FRAMES_IN_FLIGHT];
        if (!f->busy) continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT whole = {0};
        uint64_t begin = 0, end = 0;
        // Only this one tells when a frame is done. Under load some drivers answer the clock's questions long before,
        // and frames would pile up behind the music.
        BOOL done = FALSE;
        HRESULT hr = ID3D11DeviceContext_GetData(win.context, (ID3D11Asynchronous *)f->done, &done, sizeof done, D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (hr == S_FALSE) {
            all_done = false;
            break;
        }
        if (hr == S_OK) hr = ID3D11DeviceContext_GetData(win.context, (ID3D11Asynchronous *)f->whole, &whole, sizeof whole, 0);
        if (hr == S_OK) hr = ID3D11DeviceContext_GetData(win.context, (ID3D11Asynchronous *)f->begin, &begin, sizeof begin, 0);
        if (hr == S_OK) hr = ID3D11DeviceContext_GetData(win.context, (ID3D11Asynchronous *)f->end, &end, sizeof end, 0);
        f->busy = false;
        give_to_ndi(f, frame_clock.fps);
        if (FAILED(hr)) {
            atomic_fetch_add(&gpu_errors, 1);
            continue;
        }
        AcquireSRWLockExclusive(&viz.lock);
        for (int which = 0; which < COPIES; which++) {
            if (!f->copied[which]) continue;
            viz.preview_shown[which] = f->place;
            viz.preview_serial[which]++;
        }
        if (hr == S_OK && !whole.Disjoint && whole.Frequency) {
            // Queued frames overlap on the GPU's clock; count only the time since the last one ended.
            const uint64_t start = MAX(begin, viz.gpu_end);
            const float took = end > start ? (float)((double)(end - start) * 1000.0 / (double)whole.Frequency) : 0.0f;
            viz.gpu_end = end;
            if (viz.gpu_count < GPU_SAMPLES) viz.gpu_ms[viz.gpu_count++] = took;
            viz.cue_slow = f->has_cue && took > FRAME_BUDGET * 1000.0f / (float)frame_clock.fps ? viz.cue_slow + 1 : 0;
        } else viz.gpu_end = 0; // the clock may have started over
        ReleaseSRWLockExclusive(&viz.lock);
    }
    return all_done;
}

// Everything one frame's passes share.
typedef struct {
    ID3D11PixelShader *shaders[VIZ_SHADERS];
    Picture slots[VIZ_SLOTS]; // the images and media held, the others only borrowed
    float screens;
    float more[MORE_FLOATS]; // of the last VIZ_MORE, and of those before
    uint64_t parts; // of the last VIZ_PARTS
    float stretch[8]; // of the last VIZ_STRETCH
    Deforming deform; // of the last VIZ_DEFORM
    float view[ROOM_FLOATS]; // the room bodies are in now, `ViewSettings` in the shader
    float dark[ROOM_FLOATS]; // the same room as the lamp with a shadow sees it
    bool in_room; // whether one is in it already
} Frame;

#define DC win.context

static void set_constants(ID3D11Buffer *buffer, const void *data, size_t size) {
    D3D11_MAPPED_SUBRESOURCE to;
    if (FAILED(ID3D11DeviceContext_Map(DC, (ID3D11Resource *)buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &to))) return;
    memcpy(to.pData, data, size);
    ID3D11DeviceContext_Unmap(DC, (ID3D11Resource *)buffer, 0);
}

// Shaders count frames of a sixtieth of a second, so what flickers and flows does so as fast at any rate.
static uint32_t frame_of_60(void) { return (uint32_t)((uint64_t)viz.frame * 60 / frame_clock.fps); }

static void set_draw(uint32_t first, uint32_t from, uint32_t anew) { set_constants(viz.settings[DRAW_PLACE], (uint32_t[4]){frame_of_60(), first, from, anew}, 16); }

static const float nothing[4];

static void begin_pass(ID3D11RenderTargetView *target, ID3D11DepthStencilView *depth, uint32_t width, uint32_t height, bool clear) {
    // What is drawn into may not stay bound for reading.
    ID3D11ShaderResourceView *const none[VIEWS] = {0};
    ID3D11DeviceContext_PSSetShaderResources(DC, 0, VIEWS, none);
    ID3D11DeviceContext_VSSetShaderResources(DC, AT_SHAPES, 1, none);
    ID3D11DeviceContext_OMSetRenderTargets(DC, 1, &target, depth);
    const D3D11_VIEWPORT whole = {0, 0, (float)width, (float)height, 0, 1};
    ID3D11DeviceContext_RSSetViewports(DC, 1, &whole);
    if (clear) ID3D11DeviceContext_ClearRenderTargetView(DC, target, (const float[4]){0});
}

static void begin_on(const Picture *target, bool clear) { begin_pass(target->target, NULL, target->width, target->height, clear); }

static void set_state(Vertex vertex, ID3D11PixelShader *fragment, bool over, D3D11_PRIMITIVE_TOPOLOGY corners) {
    ID3D11DeviceContext_VSSetShader(DC, viz.vertices[vertex], NULL, 0);
    ID3D11DeviceContext_PSSetShader(DC, fragment, NULL, 0);
    ID3D11DeviceContext_OMSetBlendState(DC, over ? viz.over : NULL, NULL, 0xffffffff);
    ID3D11DeviceContext_IASetPrimitiveTopology(DC, corners);
}

static void read_picture(uint32_t place, const Picture *p) { ID3D11DeviceContext_PSSetShaderResources(DC, place, 1, &p->view); }

static void draw_screen(ID3D11PixelShader *fragment) {
    set_state(SCREEN_VERTEX, fragment, false, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_Draw(DC, 3, 0);
}

static bool make_picture(uint32_t index) {
    viz.picture_used[index] = viz.frame;
    Picture *p = &viz.pictures[index];
    if (p->view) return true;
    if (!picture_make(p, SCENE_FORMAT, viz.width, viz.height, FOR_DRAWING, NULL, 0)) return false;
    ID3D11DeviceContext_ClearRenderTargetView(DC, p->target, nothing);
    return true;
}

// Broken numbers would spread through trails and bloom forever, so those shapes go.
static void check_shapes(const VizShape *shapes, size_t count) {
    memcpy(viz.checked, shapes, count * sizeof *shapes);
    for (size_t i = 0; i < count; i++) {
        VizShape *s = &viz.checked[i];
        const float *f = &s->x;
        float zero = 0.0f;
        for (int k = 0; k < 15; k++) zero += f[k] * 0.0f;
        if (zero != 0.0f || s->kind > 6 || s->w <= 0.0f || s->h <= 0.0f) *s = (VizShape){0};
    }
}

// Draws the shapes in order, in runs that are quads or hollow bands and show one picture at most: unlike Metal,
// Direct3D 11 wants to know which one before it draws.
static void draw_shapes(Frame *frame, const VizPass *pass, const Picture *target) {
    enum { NO_PICTURE = VIZ_SLOTS };
    begin_on(target, true);
    ID3D11DeviceContext_VSSetShaderResources(DC, AT_SHAPES, 1, &viz.shapes_view);
    ID3D11DeviceContext_PSSetShaderResources(DC, AT_SHAPES, 1, &viz.shapes_view);
    read_picture(AT_LETTERS, &viz.letters);
    const VizShape *shapes = viz.checked + pass->first;
    float area = 0.0f;
    uint32_t made = 0, start = 0, picture = NO_PICTURE;
    bool band = false;
    for (uint32_t i = 0; i <= pass->count; i++) {
        bool is_band = false;
        uint32_t wanted = NO_PICTURE;
        if (i < pass->count) {
            const VizShape *s = &shapes[i];
            const float reach = s->stroke * 0.5f + s->glowing + 1.0f;
            const bool round = s->kind == 0 || (s->kind >= 2 && s->kind <= 4);
            is_band = made < MAX_BANDS - 1 && round && s->stroke > 0.0f && s->w > 3.0f * reach && s->w > 40.0f;
            area += is_band ? 12.6f * s->w * reach : 4.0f * (s->w + reach) * (s->h + reach);
            if (s->kind == 6) wanted = s->detail > 0.0f ? MIN((uint32_t)MIN(s->detail, (float)VIZ_SLOTS), VIZ_SLOTS - 1) : 0;
            const bool fits = is_band == band && (wanted == NO_PICTURE || picture == NO_PICTURE || wanted == picture);
            if (fits || i == start) {
                band = is_band;
                if (wanted != NO_PICTURE) picture = wanted;
                continue;
            }
        }
        if (i > start) {
            // A picture cannot be read while it is drawn into.
            const Picture *read = picture == NO_PICTURE || picture == pass->target ? &viz.clear : &frame->slots[picture];
            read_picture(AT_SHOWN, read);
            set_draw(pass->first + start, 0, 0);
            set_state(band ? BAND_VERTEX : SHAPE_VERTEX, viz.fragments[SHAPE], true, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
            ID3D11DeviceContext_DrawInstanced(DC, band ? 2 * (BAND_SEGMENTS + 1) : 4, i - start, 0, 0);
            made++;
        }
        start = i;
        band = is_band;
        picture = wanted;
    }
    frame->screens += area / ((float)CANVAS_WIDTH * CANVAS_HEIGHT);
}

static void shrink(const Picture *from, int levels) {
    for (int i = 0; i < levels; i++) {
        begin_on(&viz.bloom[i], false);
        read_picture(0, from);
        draw_screen(viz.fragments[SHRINK]);
        from = &viz.bloom[i];
    }
}

// Settings: seconds, seconds since the last frame, share of the full size.
static void run_shader(Frame *frame, const VizPass *pass, const Picture *target) {
    ID3D11PixelShader *shader = pass->first < VIZ_SHADERS ? frame->shaders[pass->first] : NULL;
    double scale = shader ? MIN(MAX(pass->set[2], 0.05), 1.0) : 1.0;
    if (scale < 1.0 && !viz.low.view && !picture_make(&viz.low, SCENE_FORMAT, target->width, target->height, FOR_DRAWING, NULL, 0)) scale = 1.0;
    const double width = round(target->width * scale), height = round(target->height * scale);
    begin_on(scale < 1.0 ? &viz.low : target, true);
    if (shader) {
        const D3D11_VIEWPORT part = {0, 0, (float)width, (float)height, 0, 1};
        ID3D11DeviceContext_RSSetViewports(DC, 1, &part);
        VizFrame uniforms = {
            .resolution = {(float)width, (float)height, 1.0f, 0.0f},
            .time = pass->set[0],
            .time_delta = pass->set[1],
            .frame = (int32_t)viz.frame,
            .sample_rate = 48000.0f,
        };
        // Channel 0 is the picture that comes in, or else what Shadertoy gives for music. With both that goes to channel 1.
        const Picture *heard = &viz.sound[pass->second ? MIN(pass->second, VIZ_EARS) - 1 : 0];
        ID3D11SamplerState *repeat[VIZ_CHANNELS];
        for (int i = 0; i < VIZ_CHANNELS; i++) {
            const Picture *channel = i == 0 ? pass->count ? &frame->slots[pass->source] : heard : i == 1 && pass->count && pass->second ? heard : &viz.black;
            uniforms.channel_resolution[i][0] = (float)channel->width;
            uniforms.channel_resolution[i][1] = (float)channel->height;
            uniforms.channel_resolution[i][2] = 1.0f;
            read_picture((uint32_t)i, channel);
            repeat[i] = viz.samplers[3];
        }
        set_constants(viz.uniforms, &uniforms, sizeof uniforms);
        ID3D11DeviceContext_PSSetConstantBuffers(DC, VIZ_UNIFORM_BINDING, 1, &viz.uniforms);
        ID3D11DeviceContext_PSSetSamplers(DC, 0, VIZ_CHANNELS, repeat);
        draw_screen(shader);
        ID3D11DeviceContext_PSSetSamplers(DC, 0, 4, viz.samplers);
    }
    if (scale == 1.0) return;
    begin_on(target, false);
    set_constants(viz.settings[SET_PLACE], (float[2]){(float)(width / target->width), (float)(height / target->height)}, 8);
    read_picture(0, &viz.low);
    draw_screen(viz.fragments[STRETCH]);
}

// Settings: how many, how fast they start, push, swirl, currents, fall, seconds of life, seconds since the last frame.
static void stir(Frame *frame, const VizPass *pass) {
    if (pass->first >= VIZ_CLOUDS) return;
    Cloud *cloud = &viz.clouds[pass->first];
    bool anew = pass->second;
    if (!cloud->buffer) {
        cloud->buffer = make_buffer(VIZ_CLOUD_SIZE * sizeof(VizSpark), sizeof(VizSpark), D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT);
        if (cloud->buffer) {
            ID3D11Device_CreateUnorderedAccessView(win.device, (ID3D11Resource *)cloud->buffer, NULL, &cloud->moving);
            ID3D11Device_CreateShaderResourceView(win.device, (ID3D11Resource *)cloud->buffer, NULL, &cloud->view);
        }
        anew = true;
    }
    if (!cloud->moving || !cloud->view) return;
    // The drawing may still be bound as what was drawn into last.
    ID3D11DeviceContext_OMSetRenderTargets(DC, 0, NULL, NULL);
    ID3D11ShaderResourceView *none = NULL;
    ID3D11UnorderedAccessView *no_moving = NULL;
    ID3D11DeviceContext_VSSetShaderResources(DC, AT_SHAPES, 1, &none);
    set_constants(viz.settings[SET_PLACE], pass->set, sizeof pass->set);
    set_draw(0, pass->count, anew);
    ID3D11DeviceContext_CSSetShader(DC, viz.stir, NULL, 0);
    ID3D11DeviceContext_CSSetConstantBuffers(DC, 0, PLACES, viz.settings);
    ID3D11DeviceContext_CSSetShaderResources(DC, 0, 1, &frame->slots[pass->source].view);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(DC, 0, 1, &cloud->moving, NULL);
    ID3D11DeviceContext_Dispatch(DC, (VIZ_CLOUD_SIZE + 63) / 64, 1, 1);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(DC, 0, 1, &no_moving, NULL);
    ID3D11DeviceContext_CSSetShaderResources(DC, 0, 1, &none);
}

// Settings: size, hue, colour, light, and 1 for the colours of the drawing they come from.
static void draw_sparks(const VizPass *pass, const Picture *target) {
    begin_on(target, true);
    if (pass->first >= VIZ_CLOUDS || !viz.clouds[pass->first].view) return;
    set_constants(viz.settings[SET_PLACE], pass->set, sizeof pass->set);
    ID3D11DeviceContext_VSSetShaderResources(DC, AT_SHAPES, 1, &viz.clouds[pass->first].view);
    set_state(SPARK_VERTEX, viz.fragments[SPARK], true, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_DrawInstanced(DC, 4, VIZ_CLOUD_SIZE, 0, 0);
}

static bool make_many(void) {
    if (viz.many_depth) return true;
    D3D11_TEXTURE2D_DESC wanted = {.Width = viz.width, .Height = viz.height, .MipLevels = 1, .ArraySize = 1, .Format = SCENE_FORMAT, .SampleDesc.Count = SOLID_SAMPLES, .BindFlags = D3D11_BIND_RENDER_TARGET};
    ID3D11Texture2D *depth = NULL;
    HRESULT hr = ID3D11Device_CreateTexture2D(win.device, &wanted, NULL, &viz.many.texture);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(win.device, (ID3D11Resource *)viz.many.texture, NULL, &viz.many.target);
    wanted.Format = DXGI_FORMAT_D32_FLOAT;
    wanted.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateTexture2D(win.device, &wanted, NULL, &depth);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateDepthStencilView(win.device, (ID3D11Resource *)depth, NULL, &viz.many_depth);
    RELEASE(depth);
    if (FAILED(hr)) picture_free(&viz.many);
    return SUCCEEDED(hr);
}

// Hands the bones of a model at this moment to the shader, and says whether it has any. The pose is `at` floats into
// what came before.
static bool put_bones(Frame *frame, const Body *body, const VizPass *pass, int at, const Body *other) {
    static const float still[8] = {-1, 0, -1};
    static float bones[ALL_BONES * BONE_FLOATS]; // only one thread draws
    if (!all_bones(body ? body->model : NULL, pass->second & HAS_POSE ? frame->more + at : still, other ? other->model : NULL, frame->deform.has_pose ? frame->deform.pose : still, bones)) return false;
    set_constants(viz.settings[BONE_PLACE], bones, sizeof bones);
    return true;
}

// What a body turns into, if anything, for the vertices to read. The caller lets go of it.
static Body *put_deform(Frame *frame, const VizPass *pass, float *set) {
    if (!(pass->second & DEFORMED)) return NULL;
    set_deform(set, &frame->deform);
    Body *other = set[DEFORM_AT + 15] > 0 && frame->deform.other != UINT32_MAX ? body_hold(frame->deform.other) : NULL;
    if (other) ID3D11DeviceContext_VSSetShaderResources(DC, AT_OTHERS, 1, &other->view);
    return other;
}

// Begins the shadow of a lamp anew.
static void begin_shadow(Frame *frame, const VizPass *pass) {
    if (!viz.shadow_depth) {
        ID3D11Texture2D *texture = NULL;
        const D3D11_TEXTURE2D_DESC wanted = {.Width = SHADOW_SIZE, .Height = SHADOW_SIZE, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_R32_TYPELESS, .SampleDesc.Count = 1, .BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE};
        const D3D11_DEPTH_STENCIL_VIEW_DESC depth = {.Format = DXGI_FORMAT_D32_FLOAT, .ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D};
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(win.device, &wanted, NULL, &texture)) && picture_view(&viz.shadow, texture, DXGI_FORMAT_R32_FLOAT))
            ID3D11Device_CreateDepthStencilView(win.device, (ID3D11Resource *)texture, &depth, &viz.shadow_depth);
        RELEASE(texture);
        if (!viz.shadow_depth) {
            picture_free(&viz.shadow);
            return;
        }
    }
    room_from_lamp(frame->dark, pass->set, frame->more);
    memcpy(frame->view + SHADOW_AT, frame->more + 8, 8 * sizeof(float));
    memcpy(frame->view + SHADOW_AT + 8, frame->more, 8 * sizeof(float));
    ID3D11DeviceContext_ClearDepthStencilView(DC, viz.shadow_depth, D3D11_CLEAR_DEPTH, 1.0f, 0);
}

// Draws how far a body is from the lamp, and nothing else.
static void draw_shadow(Frame *frame, const VizPass *pass) {
    if (frame->view[SHADOW_LAMP] < 0) return;
    Body *body = body_hold(pass->first);
    if (body && pass->count > 0) {
        float set[BODY_FLOATS] = {0};
        memcpy(set, pass->set, sizeof pass->set);
        set[ARRANGED] = (float)(pass->second >> 2 & 7);
        set_stretch(set, pass->second, frame->stretch);
        Body *other = put_deform(frame, pass, set);
        set[IS_POSED] = (float)put_bones(frame, body, pass, 8, other);
        const uint32_t corners = set_share(set, 0, body->corners, body->corners, other ? other->corners : 0);
        set_picture(set, pass->second, frame->view);
        memcpy(frame->dark + PLACE_AT, frame->more, sizeof pass->set);
        begin_pass(NULL, viz.shadow_depth, SHADOW_SIZE, SHADOW_SIZE, false);
        set_constants(viz.settings[SET_PLACE], set, sizeof set);
        set_constants(viz.settings[MORE_PLACE], frame->dark, sizeof frame->dark);
        set_draw(0, 0, 0);
        ID3D11DeviceContext_VSSetShaderResources(DC, AT_SHAPES, 1, &body->view);
        ID3D11DeviceContext_OMSetDepthStencilState(DC, viz.nearest, 0);
        if (set[AS_PICTURE] > 0) read_picture(0, &frame->slots[pass->source]);
        set_state(SOLID_VERTEX, set[AS_PICTURE] > 0 ? viz.fragments[CUTOUT] : NULL, false, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_DrawInstanced(DC, corners, pass->count, 0, 0);
        body_drop(other);
        ID3D11DeviceContext_OMSetDepthStencilState(DC, viz.no_depth, 0);
        ID3D11DeviceContext_OMSetRenderTargets(DC, 0, NULL, NULL);
    }
    body_drop(body);
}

static bool make_skins(void) {
    if (viz.skin_depth && viz.skins[0].width == viz.width && viz.skins[0].height == viz.height) return true;
    for (int i = 0; i < 2; i++) picture_free(&viz.skins[i]);
    RELEASE(viz.skin_depth);
    const D3D11_TEXTURE2D_DESC wanted = {.Width = viz.width, .Height = viz.height, .MipLevels = 1, .ArraySize = 1, .Format = DXGI_FORMAT_D32_FLOAT, .SampleDesc.Count = 1, .BindFlags = D3D11_BIND_DEPTH_STENCIL};
    ID3D11Texture2D *depth = NULL;
    if (picture_make(&viz.skins[0], SCENE_FORMAT, viz.width, viz.height, FOR_DRAWING, NULL, 0) && picture_make(&viz.skins[1], SCENE_FORMAT, viz.width, viz.height, FOR_DRAWING, NULL, 0)
        && SUCCEEDED(ID3D11Device_CreateTexture2D(win.device, &wanted, NULL, &depth))) ID3D11Device_CreateDepthStencilView(win.device, (ID3D11Resource *)depth, NULL, &viz.skin_depth);
    RELEASE(depth);
    return viz.skin_depth;
}

// Lets a shader, by its place in `target`, paint the body that comes next, as the camera sees it.
static void draw_skin(Frame *frame, const VizPass *pass) {
    if (!make_skins()) return;
    begin_pass(NULL, NULL, viz.width, viz.height, false);
    for (int i = 0; i < 2; i++) ID3D11DeviceContext_ClearRenderTargetView(DC, viz.skins[i].target, nothing);
    ID3D11DeviceContext_ClearDepthStencilView(DC, viz.skin_depth, D3D11_CLEAR_DEPTH, 1.0f, 0);
    Body *body = body_hold(pass->first);
    ID3D11PixelShader *shader = pass->target < VIZ_SHADERS ? frame->shaders[pass->target] : NULL;
    if (body && shader && pass->count > 0) {
        float set[BODY_FLOATS] = {0}, skin[SKIN_FLOATS];
        memcpy(set, pass->set, sizeof pass->set);
        set[ARRANGED] = (float)(pass->second >> 2 & 7);
        set_stretch(set, pass->second, frame->stretch);
        Body *other = put_deform(frame, pass, set);
        set[IS_POSED] = (float)put_bones(frame, body, pass, SKIN_POSE, other);
        memcpy(frame->view + PLACE_AT, frame->more, sizeof pass->set);
        set_constants(viz.settings[MORE_PLACE], frame->view, sizeof frame->view);
        ID3D11RenderTargetView *const both[2] = {viz.skins[0].target, viz.skins[1].target};
        ID3D11DeviceContext_OMSetRenderTargets(DC, 2, both, viz.skin_depth);
        ID3D11DeviceContext_OMSetDepthStencilState(DC, viz.nearest, 0);
        ID3D11DeviceContext_VSSetShaderResources(DC, AT_SHAPES, 1, &body->view);
        ID3D11DeviceContext_PSSetConstantBuffers(DC, SKIN_BINDING, 1, &viz.uniforms);
        ID3D11DeviceContext_PSSetSamplers(DC, SKIN_BINDING + 1, 1, &viz.samplers[3]);
        set_state(SKIN_VERTEX, shader, false, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        const bool taken = pass->second & 1;
        const Model *model = !body->model || body->model->part_count == 0 || pass->second & IN_KNOB_COLOURS ? NULL : body->model;
        for (uint32_t i = 0; i < (model ? model->part_count : 1); i++) {
            const ModelPart *part = model ? &model->parts[i] : NULL;
            if (part && pass->second & SOME_PARTS && !(frame->parts >> part->material & 1)) continue;
            set_skin(skin, body->model, part, set, frame->more + 8, taken);
            set_constants(viz.uniforms, skin, sizeof skin);
            read_picture(SKIN_BINDING + 1, taken ? &frame->slots[pass->source] : skin[SKIN_HAS] > 0 ? &body->textures[part->textures[OF_COLOR]] : &viz.black);
            const uint32_t corners = set_share(set, part ? part->first : 0, part ? part->count : body->corners, body->corners, other ? other->corners : 0);
            set_constants(viz.settings[SET_PLACE], set, sizeof set);
            set_draw(part ? part->first : 0, 0, 0);
            ID3D11DeviceContext_DrawInstanced(DC, corners, pass->count, 0, 0);
        }
        body_drop(other);
        ID3D11DeviceContext_OMSetDepthStencilState(DC, viz.no_depth, 0);
        ID3D11DeviceContext_OMSetRenderTargets(DC, 0, NULL, NULL);
    }
    body_drop(body);
}

// The settings are `ViewSettings` in the shader, gathered from the passes before. Its own: hue, rainbow, colour, light, width of the lines, look, how many, stagger.
static void draw_solids(Frame *frame, const VizPass *pass, const Picture *target) {
    Body *body = body_hold(pass->first);
    if (!make_many()) {
        begin_on(target, true);
        body_drop(body);
        return;
    }
    float set[BODY_FLOATS] = {0};
    memcpy(set, pass->set, sizeof pass->set);
    set[IS_TAKEN] = (float)(pass->second & 1);
    set[PIXEL_IN_POINTS] = (float)CANVAS_HEIGHT / (float)viz.height;
    set[ARRANGED] = (float)(pass->second >> 2 & 7);
    set_stretch(set, pass->second, frame->stretch);
    set_picture(set, pass->second, frame->view);
    set[PAINTED] = pass->second & IS_PAINTED && viz.skin_depth ? 1 : 0;
    memcpy(frame->view + PLACE_AT, frame->more, sizeof pass->set);
    memcpy(frame->view + MATERIAL_AT, frame->more + 8, 7 * sizeof(float));
    // Lines and clear bodies hide nothing behind them.
    const bool lines_only = pass->set[5] == 1.0f || is_clear(frame->view);
    begin_pass(viz.many.target, viz.many_depth, viz.width, viz.height, !frame->in_room);
    if (!frame->in_room) ID3D11DeviceContext_ClearDepthStencilView(DC, viz.many_depth, D3D11_CLEAR_DEPTH, 1.0f, 0);
    frame->in_room = true;
    if (body && pass->count > 0) {
        Body *other = put_deform(frame, pass, set);
        set[IS_POSED] = (float)put_bones(frame, body, pass, 16, other);
        set_constants(viz.settings[MORE_PLACE], frame->view, sizeof frame->view);
        ID3D11DeviceContext_VSSetShaderResources(DC, AT_SHAPES, 1, &body->view);
        read_picture(0, &frame->slots[pass->source]);
        read_picture(1, &viz.shadow);
        if (set[PAINTED] > 0) for (uint32_t i = 0; i < 2; i++) read_picture(5 + i, &viz.skins[i]);
        const Model *model = !body->model || body->model->part_count == 0 || pass->second & IN_KNOB_COLOURS ? NULL : body->model;
        // Glass and the like after what one sees through it.
        for (int clear = 0; clear < (model || set[AS_PICTURE] > 0 ? 2 : 1); clear++) {
            set[PART_OF_PICTURE] = (float)(clear + 1);
            const bool over = lines_only || clear;
            ID3D11DeviceContext_OMSetDepthStencilState(DC, over ? viz.all : viz.nearest, 0);
            set_state(SOLID_VERTEX, viz.fragments[SOLID], over, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            for (uint32_t i = 0; i < (model ? model->part_count : 1); i++) {
                const ModelPart *part = model ? &model->parts[i] : NULL;
            if (part && pass->second & SOME_PARTS && !(frame->parts >> part->material & 1)) continue;
                if (part && (part->clear != (clear == 1) || (pass->second & SOME_PARTS && !(frame->parts >> part->material & 1)))) continue;
                if (part) {
                    set_part(set, part, set[IS_TAKEN] > 0);
                    for (int k = 0; k < KINDS_OF_TEXTURE; k++) if (part->textures[k] >= 0 && (k != OF_COLOR || set[IS_TAKEN] == 0)) read_picture(k == OF_COLOR ? 0 : (uint32_t)k + 1, &body->textures[part->textures[k]]);
                }
                const uint32_t corners = set_share(set, part ? part->first : 0, part ? part->count : body->corners, body->corners, other ? other->corners : 0);
                set_constants(viz.settings[SET_PLACE], set, sizeof set);
                set_draw(part ? part->first : 0, 0, 0);
                ID3D11DeviceContext_DrawInstanced(DC, corners, pass->count, 0, 0);
            }
        }
        body_drop(other);
    }
    ID3D11DeviceContext_OMSetDepthStencilState(DC, viz.no_depth, 0);
    ID3D11DeviceContext_OMSetRenderTargets(DC, 0, NULL, NULL);
    if (pass->second & 2) ID3D11DeviceContext_ResolveSubresource(DC, (ID3D11Resource *)target->texture, 0, (ID3D11Resource *)viz.many.texture, 0, SCENE_FORMAT);
    body_drop(body);
}

static void run_pass(Frame *frame, const VizPass *pass) {
    bool finishing = pass->kind == VIZ_FINISH;
    if (pass->kind >= VIZ_KINDS || pass->source >= VIZ_SLOTS || (pass->second >= VIZ_SLOTS && pass->kind != VIZ_SOLID && pass->kind != VIZ_SKIN && pass->kind != VIZ_SHADE)) return;
    if (finishing && pass->target && !(pass->target == 1 ? viz.cue : viz.room).view) return;
    if (pass->kind == VIZ_STIR) return stir(frame, pass);
    if (pass->kind == VIZ_MORE) {
        memmove(frame->more + 8, frame->more, sizeof frame->more - sizeof pass->set);
        memcpy(frame->more, pass->set, sizeof pass->set);
        return;
    }
    if (pass->kind == VIZ_SPACE) {
        memcpy(frame->view, pass->set, sizeof pass->set);
        memcpy(frame->view + 8, frame->more, sizeof pass->set);
        frame->view[LAMP_COUNT] = 0;
        frame->view[SHADOW_LAMP] = -1;
        frame->in_room = false;
        return;
    }
    if (pass->kind == VIZ_LAMP) {
        const int n = (int)frame->view[LAMP_COUNT];
        if (n >= MOST_LAMPS) return;
        memcpy(frame->view + LAMPS + n * 16, pass->set, sizeof pass->set);
        memcpy(frame->view + LAMPS + n * 16 + 8, frame->more, sizeof pass->set);
        frame->view[LAMP_COUNT] = (float)(n + 1);
        return;
    }
    if (pass->kind == VIZ_DARK) return begin_shadow(frame, pass);
    if (pass->kind == VIZ_PARTS) {
        frame->parts = pass->first | (uint64_t)pass->count << 32;
        return;
    }
    if (pass->kind == VIZ_STRETCH) {
        memcpy(frame->stretch, pass->set, sizeof pass->set);
        return;
    }
    if (pass->kind == VIZ_DEFORM) {
        take_deform(&frame->deform, pass, frame->more);
        return;
    }
    if (pass->kind == VIZ_SHADE) return draw_shadow(frame, pass);
    if (pass->kind == VIZ_SKIN) return draw_skin(frame, pass);
    if (!finishing && (pass->target < VIZ_FIRST_PICTURE || pass->target >= VIZ_SLOTS)) return;
    const Picture *target = finishing ? (pass->target == 1 ? &viz.cue : pass->target ? &viz.room : &viz.target) : &viz.pictures[pass->target - VIZ_FIRST_PICTURE];
    if (pass->kind == VIZ_DRAW) return draw_shapes(frame, pass, target);
    if (pass->kind == VIZ_SHADER) return run_shader(frame, pass, target);
    if (pass->kind == VIZ_SPARKS) return draw_sparks(pass, target);
    if (pass->kind == VIZ_SOLID) return draw_solids(frame, pass, target);

    const Picture *source = &frame->slots[pass->source], *second = &frame->slots[pass->second];
    // These also read smaller copies of the picture.
    bool in_cells = pass->kind == VIZ_PIXELATE || pass->kind == VIZ_HALFTONE || pass->kind == VIZ_ASCII;
    bool soft = pass->kind == VIZ_GLOW || pass->kind == VIZ_BLUR || pass->kind == VIZ_RAYS || in_cells;
    // The same count as in `mean` in scene.hlsl.
    int copies = in_cells ? (int)MIN(MAX(floorf(log2f(MAX(pass->set[0], 1.0f) * 0.25f)), 0.0f), (float)BLOOM_LEVELS)
               : pass->kind == VIZ_RAYS ? 2 : pass->kind == VIZ_GLOW ? GLOW_LEVELS : BLOOM_LEVELS;
    if (soft) shrink(source, copies);
    begin_on(target, false);
    set_constants(viz.settings[SET_PLACE], pass->set, sizeof pass->set);
    if (pass->kind == VIZ_TUNNEL) set_constants(viz.settings[MORE_PLACE], frame->more, sizeof pass->set);
    set_draw(0, 0, 0);
    read_picture(0, source);
    if (soft) for (uint32_t i = 0; i < BLOOM_LEVELS; i++) read_picture(i + 1, &viz.bloom[i]);
    else read_picture(1, second);
    draw_screen(viz.fragments[pass->kind]);
}

// The picture Shadertoy shaders expect of music: pitches in the first row, the wave in the second.
static void write_sound(Picture *to, const float *sound, size_t len) {
    uint8_t rows[2][SOUND_WIDTH] = {0};
    if (len >= VIZ_BARS + VIZ_WAVE) {
        for (int x = 0; x < SOUND_WIDTH; x++) {
            float at = (float)x / SOUND_WIDTH * (VIZ_BARS - 1), part = at - floorf(at);
            float bar = sound[(int)at] * (1.0f - part) + sound[(int)at + 1] * part;
            rows[0][x] = (uint8_t)(MIN(MAX(bar, 0.0f), 1.0f) * 255.0f);
            rows[1][x] = (uint8_t)(MIN(MAX(sound[VIZ_BARS + x * VIZ_WAVE / SOUND_WIDTH] * 0.5f + 0.5f, 0.0f), 1.0f) * 255.0f);
        }
    }
    ID3D11DeviceContext_UpdateSubresource(DC, (ID3D11Resource *)to->texture, 0, NULL, rows, SOUND_WIDTH, 0);
}

// Copies a finished picture for the windows, which get to see it once the GPU is done.
static void copy_preview(Flight *flight, const Picture *from, uint32_t which) {
    const uint32_t place = viz.frame % PREVIEWS;
    AcquireSRWLockShared(&viz.lock);
    Picture target = picture_ref(&viz.previews[which][place]);
    ID3D11Texture2D *readable = viz.readable[which][place];
    if (readable) ID3D11Texture2D_AddRef(readable);
    ReleaseSRWLockShared(&viz.lock);
    if (which == FOR_SCREEN && target.target && target.height != from->height) {
        // From before the output changed its size: its window asks for new ones by itself.
        picture_free(&target);
        screen_stop_copies();
        for (int i = 0; i < FRAMES_IN_FLIGHT; i++) viz.flights[i].copied[FOR_SCREEN] = false;
    }
    flight->copied[which] = target.target;
    flight->place = place;
    if (target.target) {
        begin_on(&target, false);
        read_picture(0, from);
        draw_screen(viz.fragments[which == FOR_SCREEN ? SHOW : SHRINK]);
        if (readable) ID3D11DeviceContext_CopyResource(DC, (ID3D11Resource *)readable, (ID3D11Resource *)target.texture);
    }
    RELEASE(readable);
    picture_free(&target);
}

static bool draw_frame(const VizShape *shapes, size_t shape_count, const VizPass *passes, size_t pass_count, const float *sound, size_t sound_len) {
    collect();
    Flight *flight = &viz.flights[viz.frame % FRAMES_IN_FLIGHT];
    if (flight->busy) return false;
    bool has_cue = false, has_room = false;
    for (size_t i = 0; i < pass_count; i++) {
        if (passes[i].kind == VIZ_FINISH && passes[i].target) *(passes[i].target == 1 ? &has_cue : &has_room) = true;
        const uint32_t slots[3] = {passes[i].target, passes[i].source, passes[i].second};
        for (int k = 0; k < 3; k++) {
            if (slots[k] >= VIZ_FIRST_PICTURE && slots[k] < VIZ_SLOTS && !make_picture(slots[k] - VIZ_FIRST_PICTURE)) {
                atomic_fetch_add(&gpu_errors, 1);
                return false;
            }
        }
    }
    if (has_cue && !viz.cue.view) picture_make(&viz.cue, SCREEN_FORMAT, viz.width, viz.height, FOR_DRAWING, NULL, 0);
    has_cue = has_cue && viz.cue.view;
    if (has_room && !viz.room.view) picture_make(&viz.room, SCREEN_FORMAT, viz.width, viz.height, FOR_DRAWING, NULL, 0);
    has_room = has_room && viz.room.view;

    ID3D11DeviceContext_Begin(DC, (ID3D11Asynchronous *)flight->whole);
    ID3D11DeviceContext_End(DC, (ID3D11Asynchronous *)flight->begin);
    // Others use the context between frames, so nothing they left is trusted.
    ID3D11DeviceContext_ClearState(DC);
    ID3D11DeviceContext_RSSetState(DC, viz.both_sides);
    ID3D11DeviceContext_OMSetDepthStencilState(DC, viz.no_depth, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(DC, 0, PLACES, viz.settings);
    ID3D11DeviceContext_PSSetConstantBuffers(DC, 0, PLACES, viz.settings);
    ID3D11DeviceContext_PSSetSamplers(DC, 0, 4, viz.samplers);

    for (size_t e = 0; e < VIZ_EARS; e++) {
        const size_t at = e * (VIZ_BARS + VIZ_WAVE);
        if (e == 0 || at < sound_len) write_sound(&viz.sound[e], sound + at, sound_len - at);
    }
    if (shape_count > viz.max_shapes) shape_count = viz.max_shapes;
    check_shapes(shapes, shape_count);
    set_constants(viz.shapes, viz.checked, shape_count * sizeof *shapes);
    Frame frame = {0};
    AcquireSRWLockShared(&viz.lock);
    for (int i = 0; i < VIZ_SHADERS; i++) {
        frame.shaders[i] = viz.shaders[i];
        if (frame.shaders[i]) ID3D11PixelShader_AddRef(frame.shaders[i]);
    }
    for (int i = 0; i < VIZ_IMAGES; i++) frame.slots[i] = picture_ref(viz.images[i].view ? &viz.images[i] : &viz.clear);
    ReleaseSRWLockShared(&viz.lock);
    media_receive();
    for (int i = 0; i < VIZ_MEDIA; i++) if (!media_picture(i, &frame.slots[VIZ_IMAGES + i])) frame.slots[VIZ_IMAGES + i] = picture_ref(&viz.clear);
    for (int i = 0; i < VIZ_PICTURES; i++) {
        // Memory of effects that are long gone goes back.
        if (viz.frame - viz.picture_used[i] > PICTURE_LIFE) picture_free(&viz.pictures[i]);
        frame.slots[VIZ_FIRST_PICTURE + i] = viz.pictures[i].view ? viz.pictures[i] : viz.clear;
    }

    for (size_t i = 0; i < pass_count; i++) {
        if (passes[i].kind != VIZ_DRAW || (size_t)passes[i].first + passes[i].count <= shape_count) run_pass(&frame, &passes[i]);
    }
    copy_preview(flight, &viz.target, OF_OUTPUT);
    copy_preview(flight, &viz.target, FOR_SCREEN);
    flight->copied[OF_CUE] = flight->copied[OF_ROOM] = false;
    if (has_cue) copy_preview(flight, &viz.cue, OF_CUE);
    if (has_room) copy_preview(flight, &viz.room, OF_ROOM);
    ID3D11DeviceContext_OMSetRenderTargets(DC, 0, NULL, NULL);
    ID3D11DeviceContext_End(DC, (ID3D11Asynchronous *)flight->end);
    ID3D11DeviceContext_End(DC, (ID3D11Asynchronous *)flight->whole);
    if (viz.sender) spout_send(viz.sender, viz.target.texture);
    copy_for_ndi(flight);
    ID3D11DeviceContext_End(DC, (ID3D11Asynchronous *)flight->done);
    ID3D11DeviceContext_Flush(DC);
    flight->busy = true;
    flight->has_cue = has_cue;
    for (int i = 0; i < VIZ_SHADERS; i++) RELEASE(frame.shaders[i]);
    for (int i = 0; i < VIZ_FIRST_PICTURE; i++) picture_free(&frame.slots[i]);
    viz.frame++;
    if (FAILED(ID3D11Device_GetDeviceRemovedReason(win.device))) atomic_fetch_add(&gpu_errors, 1);

    AcquireSRWLockExclusive(&viz.lock);
    viz.shape_count = (float)shape_count;
    viz.screens = frame.screens;
    viz.pass_count = (float)pass_count;
    ReleaseSRWLockExclusive(&viz.lock);
    return true;
}

uint64_t viz_render(const VizShape *shapes, size_t shape_count, const VizPass *passes, size_t pass_count, const float *sound, size_t sound_len) {
    EnterCriticalSection(&win.context_lock);
    bool drawn = draw_frame(shapes, shape_count, passes, pass_count, sound, sound_len);
    LeaveCriticalSection(&win.context_lock);
    return drawn;
}

void viz_load(float *out, size_t cap) {
    if (cap < 3) return;
    AcquireSRWLockShared(&viz.lock);
    out[0] = viz.shape_count;
    out[1] = viz.screens;
    out[2] = viz.pass_count;
    ReleaseSRWLockShared(&viz.lock);
}

// --- Copies for the windows ---------------------------------------------------------------

// Makes the copies of one kind if there are none yet.
static bool make_copies(uint32_t which, uint32_t width, uint32_t height) {
    AcquireSRWLockShared(&viz.lock);
    bool there = viz.previews[which][0].view;
    ReleaseSRWLockShared(&viz.lock);
    if (there || !win.device) return there;
    Picture made[PREVIEWS] = {0};
    ID3D11Texture2D *readable[PREVIEWS] = {0};
    HANDLE handles[PREVIEWS] = {0};
    bool ok = true;
    for (int i = 0; ok && i < PREVIEWS; i++) {
        ok = picture_make(&made[i], SCREEN_FORMAT, width, height, FOR_DRAWING | (which == FOR_SCREEN ? FOR_OTHERS : 0), NULL, 0);
        if (ok && which == FOR_SCREEN) {
            IDXGIResource *shared = NULL;
            ok = SUCCEEDED(ID3D11Texture2D_QueryInterface(made[i].texture, &IID_IDXGIResource, (void **)&shared)) && SUCCEEDED(IDXGIResource_GetSharedHandle(shared, &handles[i]));
            RELEASE(shared);
        } else if (ok) {
            D3D11_TEXTURE2D_DESC wanted = {.Width = width, .Height = height, .MipLevels = 1, .ArraySize = 1, .Format = SCREEN_FORMAT, .SampleDesc.Count = 1, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
            ok = SUCCEEDED(ID3D11Device_CreateTexture2D(win.device, &wanted, NULL, &readable[i]));
        }
    }
    if (!ok) {
        for (int i = 0; i < PREVIEWS; i++) {
            picture_free(&made[i]);
            RELEASE(readable[i]);
        }
        return false;
    }
    AcquireSRWLockExclusive(&viz.lock);
    memcpy(viz.previews[which], made, sizeof made);
    memcpy(viz.readable[which], readable, sizeof readable);
    if (which == FOR_SCREEN) memcpy(viz.handles, handles, sizeof handles);
    viz.preview_shown[which] = PREVIEWS;
    ReleaseSRWLockExclusive(&viz.lock);
    return true;
}

uint64_t viz_preview_pixels(uint32_t which, uint8_t *out, size_t cap) {
    enum { STRIDE = VIZ_PANE_WIDTH * 4 };
    if (which > OF_ROOM || cap < (size_t)STRIDE * VIZ_PANE_HEIGHT || !make_copies(which, VIZ_PANE_WIDTH, VIZ_PANE_HEIGHT)) return 0;
    AcquireSRWLockShared(&viz.lock);
    const uint32_t shown = viz.preview_shown[which];
    const uint64_t serial = viz.preview_serial[which];
    ReleaseSRWLockShared(&viz.lock);
    if (shown >= PREVIEWS || serial == viz.preview_taken[which]) return 0;
    bool ok = false;
    EnterCriticalSection(&win.context_lock);
    D3D11_MAPPED_SUBRESOURCE from;
    ID3D11Resource *readable = (ID3D11Resource *)viz.readable[which][shown];
    // The GPU is done with it, unless this thread slept for three frames; then the next one will do.
    if (SUCCEEDED(ID3D11DeviceContext_Map(DC, readable, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &from))) {
        for (uint32_t y = 0; y < VIZ_PANE_HEIGHT; y++) memcpy(out + (size_t)y * STRIDE, (const uint8_t *)from.pData + (size_t)y * from.RowPitch, STRIDE);
        ID3D11DeviceContext_Unmap(DC, readable, 0);
        viz.preview_taken[which] = serial; // only this thread asks
        ok = true;
    }
    LeaveCriticalSection(&win.context_lock);
    return ok;
}

HANDLE screen_frame(uint32_t *place, uint64_t *serial) {
    if (!make_copies(FOR_SCREEN, viz.width, viz.height)) return NULL;
    AcquireSRWLockShared(&viz.lock);
    *place = viz.preview_shown[FOR_SCREEN];
    *serial = viz.preview_serial[FOR_SCREEN];
    HANDLE frame = *place < PREVIEWS ? viz.handles[*place] : NULL; // none is finished yet
    ReleaseSRWLockShared(&viz.lock);
    return frame;
}

void screen_stop_copies(void) {
    AcquireSRWLockExclusive(&viz.lock);
    for (int i = 0; i < PREVIEWS; i++) picture_free(&viz.previews[FOR_SCREEN][i]);
    viz.preview_shown[FOR_SCREEN] = PREVIEWS;
    ReleaseSRWLockExclusive(&viz.lock);
}

uint64_t viz_snapshot(const uint8_t *path, size_t path_len, uint32_t width) {
    wchar_t *file = whole_path(path, path_len);
    if (!file) return 0;
    EnterCriticalSection(&win.context_lock); // the size may change
    const uint32_t full_width = viz.width, full_height = viz.height;
    D3D11_TEXTURE2D_DESC wanted = {.Width = full_width, .Height = full_height, .MipLevels = 1, .ArraySize = 1, .Format = SCREEN_FORMAT, .SampleDesc.Count = 1, .Usage = D3D11_USAGE_STAGING, .CPUAccessFlags = D3D11_CPU_ACCESS_READ};
    ID3D11Texture2D *copy = NULL;
    uint8_t *pixels = malloc((size_t)full_width * full_height * 4);
    HRESULT hr = pixels ? ID3D11Device_CreateTexture2D(win.device, &wanted, NULL, &copy) : E_OUTOFMEMORY;
    if (SUCCEEDED(hr)) ID3D11DeviceContext_CopyResource(DC, (ID3D11Resource *)copy, (ID3D11Resource *)viz.target.texture);
    LeaveCriticalSection(&win.context_lock);
    if (SUCCEEDED(hr)) {
        D3D11_MAPPED_SUBRESOURCE from;
        // Asks again and again rather than wait inside, where it would hold up the show.
        for (;;) {
            EnterCriticalSection(&win.context_lock);
            hr = ID3D11DeviceContext_Map(DC, (ID3D11Resource *)copy, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &from);
            LeaveCriticalSection(&win.context_lock);
            if (hr != DXGI_ERROR_WAS_STILL_DRAWING) break;
            Sleep(1);
        }
        if (SUCCEEDED(hr)) {
            const size_t stride = (size_t)full_width * 4;
            for (uint32_t y = 0; y < full_height; y++) memcpy(pixels + y * stride, (const uint8_t *)from.pData + (size_t)y * from.RowPitch, stride);
            EnterCriticalSection(&win.context_lock);
            ID3D11DeviceContext_Unmap(DC, (ID3D11Resource *)copy, 0);
            LeaveCriticalSection(&win.context_lock);
        }
    }
    bool ok = SUCCEEDED(hr) && write_picture(pixels, full_width * 4, full_width, full_height, file, width);
    if (!ok) viz_fail("could not write %.*s", (int)path_len, (const char *)path);
    RELEASE(copy);
    free(pixels);
    free(file);
    return ok;
}

// --- Status -------------------------------------------------------------------------------

uint64_t viz_take_gpu_ms(float *out, size_t cap) {
    AcquireSRWLockExclusive(&viz.lock);
    size_t count = MIN(viz.gpu_count, cap);
    memcpy(out, viz.gpu_ms, count * sizeof *out);
    viz.gpu_count = 0;
    ReleaseSRWLockExclusive(&viz.lock);
    return count;
}

uint64_t viz_cue_slow(void) {
    AcquireSRWLockShared(&viz.lock);
    uint64_t slow = viz.cue_slow;
    ReleaseSRWLockShared(&viz.lock);
    return slow;
}

uint64_t viz_gpu_errors(void) { return atomic_load(&gpu_errors); }
uint64_t viz_has_clients(void) { return 2; }
// Windows tells no program how hot the machine is.
uint64_t viz_thermal_state(void) { return 0; }
void viz_request_stop(void) { atomic_store(&stop_requested, true); }
uint64_t viz_stop_requested(void) { return atomic_load(&stop_requested); }
