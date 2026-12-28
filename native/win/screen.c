// The output in a window of its own, or full screen on a projector. It shows copies of finished frames and draws on
// its own thread with its own device, so nothing that happens to it can hold up the show. The twin of ../mac/screen.m.
#include "win.h"

#include <dwmapi.h>
#include <math.h>
#include <process.h>
#include <stdatomic.h>

enum { PLACES = 8, HIDE_CURSOR = 1, CURSOR_HIDES_AFTER = 2000, LEAST_WIDTH = 320 };
static const wchar_t OUTPUT_CLASS[] = L"LivebeatOutput"; // also in app.c

typedef struct {
    HWND window;
    HANDLE thread;
    atomic_bool closing;
    atomic_uint size; // of what is inside the window, width above height
    bool full, hidden; // main thread only, as is the rest
    WINDOWPLACEMENT before;
} Output;
static Output *output; // main thread only

// --- Drawing ------------------------------------------------------------------------------

typedef struct {
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    IDXGISwapChain2 *chain;
    HANDLE ready; // the screen can take another picture
    ID3D11VertexShader *vertex;
    ID3D11PixelShader *show;
    ID3D11SamplerState *samplers[2]; // the second one, as numbered in scene.hlsl
    ID3D11RasterizerState *both_sides;
    ID3D11RenderTargetView *target;
    uint32_t width, height;
    struct { HANDLE handle; Picture picture; } frames[PLACES];
} Easel;

static bool open_easel(Easel *e, HWND window) {
    IDXGIDevice1 *ours = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIFactory2 *factory = NULL;
    IDXGISwapChain1 *chain = NULL;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    // On the same card, or it could not read our pictures.
    HRESULT hr = ID3D11Device_QueryInterface(win.device, &IID_IDXGIDevice1, (void **)&ours);
    if (SUCCEEDED(hr)) hr = IDXGIDevice1_GetAdapter(ours, &adapter);
    if (SUCCEEDED(hr)) hr = IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory2, (void **)&factory);
    if (SUCCEEDED(hr)) hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, COUNT(levels), D3D11_SDK_VERSION, &e->device, NULL, &e->context);
    DXGI_SWAP_CHAIN_DESC1 wanted = {
        .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .SampleDesc.Count = 1, .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT, .BufferCount = 2,
        .Scaling = DXGI_SCALING_NONE, .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD, .AlphaMode = DXGI_ALPHA_MODE_IGNORE, .Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT,
    };
    if (SUCCEEDED(hr)) hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)e->device, window, &wanted, NULL, NULL, &chain);
    if (SUCCEEDED(hr)) hr = IDXGIFactory2_MakeWindowAssociation(factory, window, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    if (SUCCEEDED(hr)) hr = IDXGISwapChain1_QueryInterface(chain, &IID_IDXGISwapChain2, (void **)&e->chain);
    if (SUCCEEDED(hr)) hr = IDXGISwapChain2_SetMaximumFrameLatency(e->chain, 1);
    if (SUCCEEDED(hr)) e->ready = IDXGISwapChain2_GetFrameLatencyWaitableObject(e->chain);
    ID3DBlob *vertex = SUCCEEDED(hr) ? shader_compile(scene_hlsl, scene_hlsl_len, "screen_vertex", "vs_5_0", NULL) : NULL;
    ID3DBlob *show = vertex ? shader_compile(scene_hlsl, scene_hlsl_len, "show_fragment", "ps_5_0", NULL) : NULL;
    if (SUCCEEDED(hr)) hr = show ? S_OK : E_FAIL;
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateVertexShader(e->device, ID3D10Blob_GetBufferPointer(vertex), ID3D10Blob_GetBufferSize(vertex), NULL, &e->vertex);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreatePixelShader(e->device, ID3D10Blob_GetBufferPointer(show), ID3D10Blob_GetBufferSize(show), NULL, &e->show);
    D3D11_SAMPLER_DESC sampler = {.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT, .AddressU = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressV = D3D11_TEXTURE_ADDRESS_CLAMP, .AddressW = D3D11_TEXTURE_ADDRESS_CLAMP, .ComparisonFunc = D3D11_COMPARISON_NEVER};
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateSamplerState(e->device, &sampler, &e->samplers[1]);
    D3D11_RASTERIZER_DESC sides = {.FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_NONE, .DepthClipEnable = TRUE};
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRasterizerState(e->device, &sides, &e->both_sides);
    RELEASE(vertex);
    RELEASE(show);
    RELEASE(chain);
    RELEASE(factory);
    RELEASE(adapter);
    RELEASE(ours);
    return SUCCEEDED(hr);
}

static void close_easel(Easel *e) {
    for (int i = 0; i < PLACES; i++) picture_free(&e->frames[i].picture);
    RELEASE(e->target);
    RELEASE(e->both_sides);
    RELEASE(e->samplers[1]);
    RELEASE(e->show);
    RELEASE(e->vertex);
    if (e->ready) CloseHandle(e->ready);
    if (e->context) ID3D11DeviceContext_ClearState(e->context);
    RELEASE(e->chain);
    if (e->context) ID3D11DeviceContext_Flush(e->context);
    RELEASE(e->context);
    RELEASE(e->device);
}

static bool fit(Easel *e, uint32_t width, uint32_t height) {
    if (e->target && e->width == width && e->height == height) return true;
    ID3D11Texture2D *back = NULL;
    ID3D11DeviceContext_OMSetRenderTargets(e->context, 0, NULL, NULL);
    RELEASE(e->target);
    HRESULT hr = IDXGISwapChain2_ResizeBuffers(e->chain, 0, width, height, DXGI_FORMAT_UNKNOWN, DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
    if (SUCCEEDED(hr)) hr = IDXGISwapChain2_GetBuffer(e->chain, 0, &IID_ID3D11Texture2D, (void **)&back);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(e->device, (ID3D11Resource *)back, NULL, &e->target);
    RELEASE(back);
    e->width = width;
    e->height = height;
    return SUCCEEDED(hr);
}

// The last finished frame as this device sees it, NULL while there is none.
static const Picture *newest(Easel *e) {
    uint32_t place = 0;
    uint64_t serial = 0;
    HANDLE handle = screen_frame(&place, &serial);
    if (!handle || place >= PLACES) return NULL;
    if (e->frames[place].handle != handle) {
        ID3D11Texture2D *texture = NULL;
        picture_free(&e->frames[place].picture);
        e->frames[place].handle = NULL;
        if (FAILED(ID3D11Device_OpenSharedResource(e->device, handle, &IID_ID3D11Texture2D, (void **)&texture))) return NULL;
        D3D11_TEXTURE2D_DESC size;
        ID3D11Texture2D_GetDesc(texture, &size);
        Picture *p = &e->frames[place].picture;
        *p = (Picture){.texture = texture, .width = size.Width, .height = size.Height};
        if (FAILED(ID3D11Device_CreateShaderResourceView(e->device, (ID3D11Resource *)texture, NULL, &p->view))) {
            picture_free(p);
            return NULL;
        }
        e->frames[place].handle = handle;
    }
    return &e->frames[place].picture;
}

static void paint(Easel *e) {
    const Picture *frame = newest(e);
    static const float black[4] = {0, 0, 0, 1};
    ID3D11DeviceContext_ClearRenderTargetView(e->context, e->target, black);
    if (frame) {
        // The whole picture, with black beside it where the screen has another shape.
        const double w = e->width, h = e->height, scale = MIN(w / frame->width, h / frame->height);
        const double shown_w = round(frame->width * scale), shown_h = round(frame->height * scale);
        const D3D11_VIEWPORT part = {(float)floor((w - shown_w) / 2), (float)floor((h - shown_h) / 2), (float)shown_w, (float)shown_h, 0, 1};
        ID3D11DeviceContext_RSSetViewports(e->context, 1, &part);
        ID3D11DeviceContext_RSSetState(e->context, e->both_sides);
        ID3D11DeviceContext_IASetPrimitiveTopology(e->context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(e->context, e->vertex, NULL, 0);
        ID3D11DeviceContext_PSSetShader(e->context, e->show, NULL, 0);
        ID3D11DeviceContext_PSSetSamplers(e->context, 0, 2, e->samplers);
        ID3D11DeviceContext_PSSetShaderResources(e->context, 0, 1, &frame->view);
        ID3D11DeviceContext_OMSetRenderTargets(e->context, 1, &e->target, NULL);
        ID3D11DeviceContext_Draw(e->context, 3, 0);
    }
}

static unsigned __stdcall run(void *context) {
    Output *o = context;
    SetThreadDescription(GetCurrentThread(), L"livebeat window");
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED); // keeps the projector on
    Easel e = {0};
    const bool ok = open_easel(&e, o->window);
    while (ok && !atomic_load(&o->closing)) {
        const uint32_t size = atomic_load(&o->size), width = size >> 16, height = size & 0xFFFF;
        if (width == 0 || height == 0) { // minimised
            Sleep(50);
            continue;
        }
        WaitForSingleObjectEx(e.ready, 100, TRUE);
        if (!fit(&e, width, height)) {
            Sleep(50);
            continue;
        }
        paint(&e);
        const HRESULT hr = IDXGISwapChain2_Present(e.chain, 1, 0);
        if (hr == DXGI_STATUS_OCCLUDED) Sleep(16);
        else if (FAILED(hr)) break;
    }
    close_easel(&e);
    SetThreadExecutionState(ES_CONTINUOUS);
    return 0;
}

// --- Window -------------------------------------------------------------------------------

static void toggle_full(Output *o) {
    const DWORD style = (DWORD)GetWindowLongPtrW(o->window, GWL_STYLE);
    if (!o->full) {
        MONITORINFO on = {.cbSize = sizeof on};
        o->before.length = sizeof o->before;
        if (!GetWindowPlacement(o->window, &o->before) || !GetMonitorInfoW(MonitorFromWindow(o->window, MONITOR_DEFAULTTONEAREST), &on)) return;
        o->full = true;
        SetWindowLongPtrW(o->window, GWL_STYLE, style & ~(DWORD)WS_OVERLAPPEDWINDOW);
        SetWindowPos(o->window, HWND_TOPMOST, on.rcMonitor.left, on.rcMonitor.top, on.rcMonitor.right - on.rcMonitor.left, on.rcMonitor.bottom - on.rcMonitor.top, SWP_FRAMECHANGED);
        SetTimer(o->window, HIDE_CURSOR, CURSOR_HIDES_AFTER, NULL);
    } else {
        o->full = false;
        SetWindowLongPtrW(o->window, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(o->window, &o->before);
        SetWindowPos(o->window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_FRAMECHANGED);
    }
}

// What the frame adds around the picture.
static SIZE frame_of(HWND window) {
    RECT frame = {0};
    AdjustWindowRectExForDpi(&frame, (DWORD)GetWindowLongPtrW(window, GWL_STYLE), FALSE, (DWORD)GetWindowLongPtrW(window, GWL_EXSTYLE), GetDpiForWindow(window));
    return (SIZE){frame.right - frame.left, frame.bottom - frame.top};
}

static LRESULT CALLBACK on_message(HWND window, UINT message, WPARAM w, LPARAM l) {
    Output *o = output;
    if (!o || o->window != window) return DefWindowProcW(window, message, w, l);
    switch (message) {
        case WM_SIZE: atomic_store(&o->size, w == SIZE_MINIMIZED ? 0 : (uint32_t)LOWORD(l) << 16 | HIWORD(l)); return 0;
        case WM_SIZING: {
            // Keeps the picture's shape: the side that is not dragged follows.
            RECT *to = (RECT *)l;
            const SIZE frame = frame_of(window);
            const LONG width = to->right - to->left - frame.cx, height = to->bottom - to->top - frame.cy;
            if (w == WMSZ_TOP || w == WMSZ_BOTTOM) to->right = to->left + height * 16 / 9 + frame.cx;
            else if (w == WMSZ_TOPLEFT || w == WMSZ_TOPRIGHT) to->top = to->bottom - width * 9 / 16 - frame.cy;
            else to->bottom = to->top + width * 9 / 16 + frame.cy;
            return TRUE;
        }
        case WM_GETMINMAXINFO: {
            const SIZE frame = frame_of(window);
            const LONG width = MulDiv(LEAST_WIDTH, (int)GetDpiForWindow(window), 96);
            ((MINMAXINFO *)l)->ptMinTrackSize = (POINT){width + frame.cx, width * 9 / 16 + frame.cy};
            return 0;
        }
        case WM_DPICHANGED: {
            const RECT *to = (const RECT *)l;
            SetWindowPos(window, NULL, to->left, to->top, to->right - to->left, to->bottom - to->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: ValidateRect(window, NULL); return 0;
        case WM_LBUTTONDBLCLK: toggle_full(o); return 0;
        case WM_MOUSEMOVE: {
            static LPARAM last;
            if (l != last) o->hidden = false; // Windows also sends this when nothing moved
            last = l;
            if (o->full && !o->hidden) SetTimer(window, HIDE_CURSOR, CURSOR_HIDES_AFTER, NULL);
            return 0;
        }
        case WM_TIMER:
            KillTimer(window, HIDE_CURSOR);
            if (o->full) {
                o->hidden = true;
                SetCursor(NULL);
            }
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(l) != HTCLIENT) break;
            SetCursor(o->full && o->hidden ? NULL : LoadCursorW(NULL, (LPCWSTR)IDC_ARROW));
            return TRUE;
        case WM_KEYDOWN:
            if (w == VK_ESCAPE && o->full) toggle_full(o);
            // Shortcuts mean the app's own window, so scenes change by key from here too.
            else if (GetKeyState(VK_CONTROL) < 0 && app_window()) SendMessageW(app_window(), message, w, l);
            return 0;
        case WM_CLOSE: viz_screen_show(0); return 0;
        default: break;
    }
    return DefWindowProcW(window, message, w, l);
}

static void open_output(void) {
    static bool known;
    if (!known) {
        WNDCLASSEXW about = {.cbSize = sizeof about, .style = CS_DBLCLKS, .lpfnWndProc = on_message, .hInstance = GetModuleHandleW(NULL), .hbrBackground = GetStockObject(BLACK_BRUSH), .lpszClassName = OUTPUT_CLASS};
        known = RegisterClassExW(&about);
    }
    HWND app = app_window();
    MONITORINFO on = {.cbSize = sizeof on};
    GetMonitorInfoW(app ? MonitorFromWindow(app, MONITOR_DEFAULTTONEAREST) : MonitorFromPoint((POINT){0}, MONITOR_DEFAULTTOPRIMARY), &on);
    const int dpi = app ? (int)GetDpiForWindow(app) : 96, width = MulDiv(960, dpi, 96), height = MulDiv(540, dpi, 96);
    RECT place = {0, 0, width, height};
    AdjustWindowRectExForDpi(&place, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_TOPMOST, (UINT)dpi);
    const int w = place.right - place.left, h = place.bottom - place.top;
    Output *o = calloc(1, sizeof *o);
    if (!o) return;
    o->window = CreateWindowExW(WS_EX_TOPMOST, OUTPUT_CLASS, L"Livebeat output", WS_OVERLAPPEDWINDOW, (on.rcWork.left + on.rcWork.right - w) / 2, (on.rcWork.top + on.rcWork.bottom - h) / 2, w, h, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!o->window) {
        free(o);
        return;
    }
    if (app) SendMessageW(o->window, WM_SETICON, ICON_BIG, SendMessageW(app, WM_GETICON, ICON_BIG, 0)), SendMessageW(o->window, WM_SETICON, ICON_SMALL, SendMessageW(app, WM_GETICON, ICON_SMALL, 0));
    DwmSetWindowAttribute(o->window, DWMWA_USE_IMMERSIVE_DARK_MODE, &(BOOL){TRUE}, sizeof(BOOL));
    RECT inside;
    GetClientRect(o->window, &inside);
    atomic_store(&o->size, (uint32_t)inside.right << 16 | (uint32_t)inside.bottom);
    output = o;
    ShowWindow(o->window, SW_SHOW);
    o->thread = (HANDLE)_beginthreadex(NULL, 0, run, o, 0, NULL);
}

uint32_t viz_screen_is_open(void) { return output != NULL; }

void viz_screen_show(uint32_t open) {
    if (open) {
        if (!output && win.device) open_output();
        return;
    }
    Output *old = output;
    if (!old) return;
    atomic_store(&old->closing, true);
    // The drawing thread may still need an answer from the window, which only this thread can give.
    while (old->thread && MsgWaitForMultipleObjects(1, &old->thread, FALSE, INFINITE, QS_SENDMESSAGE) != WAIT_OBJECT_0) {
        MSG unused;
        PeekMessageW(&unused, NULL, 0, 0, PM_NOREMOVE);
    }
    if (old->thread) CloseHandle(old->thread);
    output = NULL;
    DestroyWindow(old->window);
    free(old);
    screen_stop_copies();
}
