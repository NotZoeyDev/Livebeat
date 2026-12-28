// A Spout receiver that measures what another program such as OBS actually gets. The twin of ../mac/probe.m.
#include "win.h"

#include <stdio.h>

#include "spout.h"

uint64_t viz_probe(const uint8_t *name, size_t name_len, double seconds, const uint8_t *png, size_t png_len, double *out, size_t out_len) {
    char wanted[256];
    if (out_len < 5 || name_len >= sizeof wanted) {
        viz_fail(out_len < 5 ? "viz_probe needs five results" : "the Spout name is too long");
        return 0;
    }
    memcpy(wanted, name, name_len);
    wanted[name_len] = 0;
    for (int i = 0; i < 30 && !spout_is_sending(wanted); i++) Sleep(100);
    if (!spout_is_sending(wanted)) {
        viz_fail("no Spout sender named \"%s\"", wanted);
        return 0;
    }
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *context = NULL;
    ID3D11Texture2D *copy = NULL, *frame = NULL;
    IDXGIFactory6 *factory = NULL;
    IDXGIAdapter1 *adapter = NULL;
    // The card the renderer picks as well; one card cannot read what is on another.
    if (SUCCEEDED(CreateDXGIFactory1(&IID_IDXGIFactory6, (void **)&factory))) IDXGIFactory6_EnumAdapterByGpuPreference(factory, 0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, &IID_IDXGIAdapter1, (void **)&adapter);
    HRESULT hr = D3D11CreateDevice((IDXGIAdapter *)adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0, D3D11_SDK_VERSION, &device, NULL, &context);
    RELEASE(adapter);
    RELEASE(factory);
    SpoutEnd *receiver = SUCCEEDED(hr) ? spout_receiver(device, wanted) : NULL;
    uint64_t frames = 0;
    double first = 0, last = 0, longest = 0;
    HANDLE tick = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    for (double end = seconds_now() + seconds; receiver && seconds_now() < end;) {
        int fresh = 0;
        frame = spout_receive(receiver, &fresh);
        if (frame && fresh) {
            const double now = seconds_now();
            if (frames++ == 0) first = now;
            else longest = MAX(longest, now - last);
            last = now;
        }
        LARGE_INTEGER wait = {.QuadPart = -5000}; // half a millisecond
        if (tick && SetWaitableTimer(tick, &wait, 0, NULL, NULL, FALSE)) WaitForSingleObject(tick, 10);
        else Sleep(1);
    }
    if (tick) CloseHandle(tick);
    out[0] = (double)frames;
    out[1] = frames > 1 ? (double)(frames - 1) / (last - first) : 0.0;
    out[2] = longest * 1000.0;
    bool wrote = false;
    if (frame) {
        D3D11_TEXTURE2D_DESC wants;
        D3D11_MAPPED_SUBRESOURCE pixels;
        ID3D11Texture2D_GetDesc(frame, &wants);
        out[3] = wants.Width;
        out[4] = wants.Height;
        wants.Usage = D3D11_USAGE_STAGING;
        wants.BindFlags = wants.MiscFlags = 0;
        wants.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        wchar_t *file = whole_path(png, png_len);
        if (file && wants.Format == DXGI_FORMAT_B8G8R8A8_UNORM && SUCCEEDED(ID3D11Device_CreateTexture2D(device, &wants, NULL, &copy))) {
            ID3D11DeviceContext_CopyResource(context, (ID3D11Resource *)copy, (ID3D11Resource *)frame);
            if (SUCCEEDED(ID3D11DeviceContext_Map(context, (ID3D11Resource *)copy, 0, D3D11_MAP_READ, 0, &pixels))) {
                wrote = write_picture(pixels.pData, pixels.RowPitch, wants.Width, wants.Height, file, 0);
                ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)copy, 0);
            }
        }
        free(file);
    }
    if (!wrote) viz_fail(frame ? "could not write %.*s" : "the sender sent no frame for %.*s", (int)png_len, (const char *)png);
    RELEASE(copy);
    spout_receiver_close(receiver);
    RELEASE(context);
    RELEASE(device);
    return wrote;
}
