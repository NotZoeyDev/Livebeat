// Text between Blood and Windows, and still images through Windows Imaging.
#include "win.h"

#include <immintrin.h>
#include <math.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <stdio.h>
#include <wincodec.h>

// --- Text ---------------------------------------------------------------------------------

wchar_t *wide(const uint8_t *text, size_t len) {
    if (len > INT_MAX) return NULL;
    const int count = len ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)text, (int)len, NULL, 0) : 0;
    if (len && !count) return NULL;
    wchar_t *made = malloc(((size_t)count + 1) * sizeof *made);
    if (!made) return NULL;
    if (count) MultiByteToWideChar(CP_UTF8, 0, (const char *)text, (int)len, made, count);
    made[count] = 0;
    return made;
}

char *narrow(const wchar_t *text) {
    const int count = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
    char *made = count ? malloc((size_t)count) : NULL;
    if (made) WideCharToMultiByte(CP_UTF8, 0, text, -1, made, count, NULL, NULL);
    return made;
}

size_t give_text(const char *text, uint8_t *out, size_t cap) {
    const size_t len = text ? strlen(text) : 0;
    if (len) memcpy(out, text, MIN(len, cap));
    return len;
}

const char *what_failed(HRESULT hr) {
    static _Thread_local char text[320];
    wchar_t said[256];
    DWORD len = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_MAX_WIDTH_MASK, NULL, (DWORD)hr, 0, said, COUNT(said), NULL);
    while (len > 0 && (said[len - 1] == L' ' || said[len - 1] == L'.')) said[--len] = 0;
    if (len == 0 || !WideCharToMultiByte(CP_UTF8, 0, said, -1, text, sizeof text, NULL, NULL)) snprintf(text, sizeof text, "Windows error 0x%08lx", (unsigned long)hr);
    return text;
}

wchar_t *whole_path(const uint8_t *path, size_t len) {
    wchar_t *given = wide(path, len), *home = NULL, *joined = NULL;
    if (given && given[0] == L'~' && (given[1] == 0 || given[1] == L'/' || given[1] == L'\\') && SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_Profile, 0, NULL, &home))) {
        const size_t room = wcslen(home) + wcslen(given) + 1;
        joined = malloc(room * sizeof *joined);
        if (joined) swprintf(joined, room, L"%ls%ls", home, given + 1);
        free(given);
        given = joined;
    }
    CoTaskMemFree(home);
    const DWORD room = given ? GetFullPathNameW(given, 0, NULL, NULL) : 0;
    wchar_t *made = room ? malloc(room * sizeof *made) : NULL;
    if (made && !GetFullPathNameW(given, room, made, NULL)) {
        free(made);
        made = NULL;
    }
    free(given);
    if (!made) viz_fail("the path %.*s cannot be read", (int)MIN(len, 512), (const char *)path);
    return made;
}

const wchar_t *file_name(const wchar_t *path) { return PathFindFileNameW(path); }

bool is_image_name(const wchar_t *name) {
    static const wchar_t *const ends[] = {L".png", L".jpg", L".jpeg", L".jfif", L".gif", L".bmp", L".tif", L".tiff", L".webp", L".heic", L".heif", L".avif", L".ico", L".dds", L".jxr"};
    const wchar_t *end = PathFindExtensionW(name);
    for (size_t i = 0; i < COUNT(ends); i++) if (_wcsicmp(end, ends[i]) == 0) return true;
    return false;
}

// --- Images -------------------------------------------------------------------------------

// Premultiplied linear light, so filtering never drags a dark fringe around the edge. All processors that run
// Blood have F16C.
__attribute__((target("f16c"))) static void to_linear(const uint8_t *from, uint16_t *to, size_t count) {
    static float table[256];
    if (table[255] == 0.0f) for (int i = 0; i < 256; i++) table[i] = i <= 10 ? i / 255.0f / 12.92f : powf((i / 255.0f + 0.055f) / 1.055f, 2.4f);
    for (size_t i = 0; i < count; i++, from += 4, to += 4) {
        const float alpha = from[3] / 255.0f;
        const __m128 texel = _mm_set_ps(alpha, table[from[0]] * alpha, table[from[1]] * alpha, table[from[2]] * alpha);
        _mm_storel_epi64((__m128i *)to, _mm_cvtps_ph(texel, _MM_FROUND_TO_NEAREST_INT));
    }
}

// `*from` as `next` made it, and lets go of what it was made from.
static void step_to(IWICBitmapSource **from, void *next) {
    IWICBitmapSource_Release(*from);
    *from = next;
}

// Turns photos upright as the camera noted. The rotator reads its source in any order, so that is decoded first.
static void turn_upright(IWICImagingFactory *wic, IWICBitmapFrameDecode *frame, IWICBitmapSource **image) {
    static const WICBitmapTransformOptions turns[9] = {
        [2] = WICBitmapTransformFlipHorizontal, [3] = WICBitmapTransformRotate180, [4] = WICBitmapTransformFlipVertical,
        [5] = WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal, [6] = WICBitmapTransformRotate90,
        [7] = WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal, [8] = WICBitmapTransformRotate270};
    IWICMetadataQueryReader *notes = NULL;
    PROPVARIANT value;
    PropVariantInit(&value);
    if (FAILED(IWICBitmapFrameDecode_GetMetadataQueryReader(frame, &notes))) return;
    const bool noted = SUCCEEDED(IWICMetadataQueryReader_GetMetadataByName(notes, L"System.Photo.Orientation", &value)) && value.vt == VT_UI2 && value.uiVal >= 2 && value.uiVal <= 8;
    IWICMetadataQueryReader_Release(notes);
    IWICBitmap *whole = NULL;
    IWICBitmapFlipRotator *turned = NULL;
    if (noted && SUCCEEDED(IWICImagingFactory_CreateBitmapFromSource(wic, *image, WICBitmapCacheOnLoad, &whole))
        && SUCCEEDED(IWICImagingFactory_CreateBitmapFlipRotator(wic, &turned))
        && SUCCEEDED(IWICBitmapFlipRotator_Initialize(turned, (IWICBitmapSource *)whole, turns[value.uiVal]))) step_to(image, turned);
    else RELEASE(turned);
    RELEASE(whole);
    PropVariantClear(&value);
}

// Photos from phones have more colours than sRGB and say so in a profile.
static bool from_profile(IWICImagingFactory *wic, IWICBitmapFrameDecode *frame, IWICBitmapSource **image) {
    UINT count = 0;
    IWICColorContext *given = NULL, *wanted = NULL;
    IWICColorTransform *made = NULL;
    WICColorContextType type = WICColorContextUninitialized;
    UINT space = 1; // sRGB
    bool ok = SUCCEEDED(IWICImagingFactory_CreateColorContext(wic, &given)) && SUCCEEDED(IWICBitmapFrameDecode_GetColorContexts(frame, 1, &given, &count)) && count > 0
           && SUCCEEDED(IWICColorContext_GetType(given, &type));
    if (ok && type == WICColorContextExifColorSpace) ok = SUCCEEDED(IWICColorContext_GetExifColorSpace(given, &space)) && space == 2; // Adobe RGB
    ok = ok && SUCCEEDED(IWICImagingFactory_CreateColorContext(wic, &wanted)) && SUCCEEDED(IWICColorContext_InitializeFromExifColorSpace(wanted, 1))
      && SUCCEEDED(IWICImagingFactory_CreateColorTransformer(wic, &made)) && SUCCEEDED(IWICColorTransform_Initialize(made, *image, given, wanted, &GUID_WICPixelFormat32bppBGRA));
    if (ok) step_to(image, made);
    else RELEASE(made);
    RELEASE(given);
    RELEASE(wanted);
    return ok;
}

// --- Fonts, for ../font.c -------------------------------------------------------------------

bool viz_font_find(const char *family, uint32_t style, VizFontFile *found) {
    wchar_t *name = wide((const uint8_t *)family, strlen(family)), given[LF_FACESIZE] = {0};
    HDC dc = CreateCompatibleDC(NULL);
    HFONT font = name && wcslen(name) < LF_FACESIZE
        ? CreateFontW(-100, 0, 0, 0, style & 1 ? FW_BOLD : FW_NORMAL, (style & 2) != 0, FALSE, FALSE, DEFAULT_CHARSET, OUT_OUTLINE_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH, name) : NULL;
    HGDIOBJ before = dc && font ? SelectObject(dc, font) : NULL;
    // Windows always finds something, so see whether that is the one.
    if (before && GetTextFaceW(dc, LF_FACESIZE, given) && _wcsicmp(given, name) == 0) {
        const DWORD whole = 0x66637474; // "ttcf": the file with several fonts, where this one is the last part it gives
        const DWORD own = GetFontData(dc, 0, 0, NULL, 0), all = GetFontData(dc, whole, 0, NULL, 0);
        const bool several = all != GDI_ERROR && all > 0;
        const DWORD len = several ? all : own;
        if (len != GDI_ERROR && len > 0 && (found->data = malloc(len))) {
            if (GetFontData(dc, several ? whole : 0, 0, found->data, len) == len) {
                found->len = len;
                found->offset = several && own != GDI_ERROR && own < all ? all - own : 0;
            } else {
                free(found->data);
                found->data = NULL;
            }
        }
    }
    if (before) SelectObject(dc, before);
    if (font) DeleteObject(font);
    if (dc) DeleteDC(dc);
    free(name);
    return found->data;
}

typedef struct { uint8_t *out; size_t cap, len; } Names;

static int CALLBACK add_name(const LOGFONTW *font, const TEXTMETRICW *size, DWORD kind, LPARAM context) {
    Names *all = (Names *)context;
    const DWORD flags = kind & TRUETYPE_FONTTYPE ? NTM_TT_OPENTYPE : ((const NEWTEXTMETRICEXW *)size)->ntmTm.ntmFlags;
    // Those with an @ are for writing downwards, and old bitmap fonts have no outlines.
    if (font->lfFaceName[0] == L'@' || (kind & RASTER_FONTTYPE) || !(flags & (NTM_TT_OPENTYPE | NTM_PS_OPENTYPE))) return 1;
    char *name = narrow(font->lfFaceName);
    const size_t more = name ? strlen(name) : 0;
    if (more && all->len + more + 1 <= all->cap) {
        memcpy(all->out + all->len, name, more);
        all->out[all->len + more] = '\n';
        all->len += more + 1;
    }
    free(name);
    return 1;
}

uint64_t viz_font_names(uint8_t *out, size_t cap) {
    Names all = {out, cap, 0};
    HDC dc = CreateCompatibleDC(NULL);
    LOGFONTW any = {.lfCharSet = DEFAULT_CHARSET};
    if (dc) EnumFontFamiliesExW(dc, &any, add_name, (LPARAM)&all, 0);
    if (dc) DeleteDC(dc);
    return all.len;
}

// --- Images -------------------------------------------------------------------------------

bool read_image(const wchar_t *file, uint32_t largest, Picture *made) {
    *made = (Picture){0};
    const bool started = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
    IWICImagingFactory *wic = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    IWICBitmapSource *image = NULL;
    UINT w = 0, h = 0;
    HRESULT hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&wic);
    if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateDecoderFromFilename(wic, file, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder);
    if (SUCCEEDED(hr)) hr = IWICBitmapDecoder_GetFrame(decoder, 0, &frame);
    if (SUCCEEDED(hr)) hr = IWICBitmapFrameDecode_QueryInterface(frame, &IID_IWICBitmapSource, (void **)&image);
    if (SUCCEEDED(hr)) hr = IWICBitmapSource_GetSize(image, &w, &h);
    if (SUCCEEDED(hr) && largest > 0 && MAX(w, h) > largest) {
        const double scale = (double)largest / MAX(w, h);
        IWICBitmapScaler *scaler = NULL;
        hr = IWICImagingFactory_CreateBitmapScaler(wic, &scaler);
        if (SUCCEEDED(hr)) hr = IWICBitmapScaler_Initialize(scaler, image, MAX((UINT)lround(w * scale), 1), MAX((UINT)lround(h * scale), 1), WICBitmapInterpolationModeFant);
        if (SUCCEEDED(hr)) step_to(&image, scaler);
        else RELEASE(scaler);
    }
    if (SUCCEEDED(hr) && largest > 0) turn_upright(wic, frame, &image);
    if (SUCCEEDED(hr) && !from_profile(wic, frame, &image)) {
        IWICFormatConverter *plain = NULL;
        hr = IWICImagingFactory_CreateFormatConverter(wic, &plain);
        if (SUCCEEDED(hr)) hr = IWICFormatConverter_Initialize(plain, image, &GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom);
        if (SUCCEEDED(hr)) step_to(&image, plain);
        else RELEASE(plain);
    }
    if (SUCCEEDED(hr)) hr = IWICBitmapSource_GetSize(image, &w, &h);
    uint8_t *pixels = NULL;
    uint16_t *linear = NULL;
    const bool too_large = SUCCEEDED(hr) && (w > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || h > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION);
    if (SUCCEEDED(hr) && !too_large) {
        pixels = malloc((size_t)w * h * 4);
        linear = malloc((size_t)w * h * 4 * sizeof *linear);
        hr = pixels && linear ? S_OK : E_OUTOFMEMORY;
        // In parts, as Windows Imaging counts bytes in 32 bits.
        for (UINT y = 0; SUCCEEDED(hr) && y < h; y += 1024) {
            const WICRect rows = {0, (INT)y, (INT)w, (INT)MIN(h - y, 1024)};
            hr = IWICBitmapSource_CopyPixels(image, &rows, w * 4, w * 4 * (UINT)rows.Height, pixels + (size_t)y * w * 4);
        }
    }
    char *name = narrow(file);
    bool ok = false;
    if (too_large) viz_fail("the image is too large: %ux%u", w, h);
    else if (FAILED(hr)) viz_fail("could not read %s: %s", name, what_failed(hr));
    else {
        to_linear(pixels, linear, (size_t)w * h);
        ok = picture_make(made, DXGI_FORMAT_R16G16B16A16_FLOAT, w, h, WITH_MIPS, linear, w * 8);
        if (!ok) viz_fail("the image is too large: %ux%u", w, h);
    }
    free(name);
    free(pixels);
    free(linear);
    RELEASE(image);
    RELEASE(frame);
    RELEASE(decoder);
    RELEASE(wic);
    if (started) CoUninitialize();
    return ok;
}

bool write_picture(const uint8_t *bgra, uint32_t stride, uint32_t w, uint32_t h, const wchar_t *file, uint32_t width) {
    const bool started = SUCCEEDED(CoInitializeEx(NULL, COINIT_MULTITHREADED));
    const bool jpeg = _wcsicmp(PathFindExtensionW(file), L".jpg") == 0;
    IWICImagingFactory *wic = NULL;
    IWICBitmap *whole = NULL;
    IWICBitmapScaler *small = NULL;
    IWICStream *stream = NULL;
    IWICBitmapEncoder *encoder = NULL;
    IWICBitmapFrameEncode *frame = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&wic);
    if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateBitmapFromMemory(wic, w, h, &GUID_WICPixelFormat32bppBGR, stride, stride * h, (BYTE *)bgra, &whole);
    IWICBitmapSource *source = (IWICBitmapSource *)whole;
    if (SUCCEEDED(hr) && width > 0 && width < w) {
        hr = IWICImagingFactory_CreateBitmapScaler(wic, &small);
        if (SUCCEEDED(hr)) hr = IWICBitmapScaler_Initialize(small, source, width, (UINT)((uint64_t)h * width / w), WICBitmapInterpolationModeFant);
        source = (IWICBitmapSource *)small;
    }
    if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateStream(wic, &stream);
    if (SUCCEEDED(hr)) hr = IWICStream_InitializeFromFilename(stream, file, GENERIC_WRITE);
    if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateEncoder(wic, jpeg ? &GUID_ContainerFormatJpeg : &GUID_ContainerFormatPng, NULL, &encoder);
    if (SUCCEEDED(hr)) hr = IWICBitmapEncoder_Initialize(encoder, (IStream *)stream, WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = IWICBitmapEncoder_CreateNewFrame(encoder, &frame, NULL);
    if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_Initialize(frame, NULL);
    if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_WriteSource(frame, source, NULL);
    if (SUCCEEDED(hr)) hr = IWICBitmapFrameEncode_Commit(frame);
    if (SUCCEEDED(hr)) hr = IWICBitmapEncoder_Commit(encoder);
    RELEASE(frame);
    RELEASE(encoder);
    RELEASE(stream);
    RELEASE(small);
    RELEASE(whole);
    RELEASE(wic);
    if (started) CoUninitialize();
    return SUCCEEDED(hr);
}
