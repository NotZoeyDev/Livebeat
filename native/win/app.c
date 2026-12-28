// What the app needs from Windows around its window: the File menu, its icon, file windows, the clipboard, and what
// a program needs to know to run itself. The twin of ../menu.m and of the ends of ../engine.m and ../agent.m.
#include "win.h"

#include <math.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <stdio.h>
#include <uxtheme.h>
#include <wincodec.h>

static const wchar_t OUTPUT_CLASS[] = L"LivebeatOutput"; // also in screen.c

static BOOL CALLBACK is_app_window(HWND window, LPARAM found) {
    wchar_t name[64];
    if (!IsWindowVisible(window) || GetWindow(window, GW_OWNER) || !GetClassNameW(window, name, COUNT(name)) || wcscmp(name, OUTPUT_CLASS) == 0) return TRUE;
    *(HWND *)found = window;
    return FALSE;
}

HWND app_window(void) {
    static HWND known; // main thread only
    if (known && !IsWindow(known)) known = NULL;
    if (!known) EnumThreadWindows(GetCurrentThreadId(), is_app_window, (LPARAM)&known);
    return known;
}

// --- Icon ---------------------------------------------------------------------------------

static HICON make_icon(IWICImagingFactory *wic, IWICBitmapSource *picture, int size) {
    IWICBitmapScaler *small = NULL;
    IWICFormatConverter *plain = NULL;
    uint8_t *pixels = calloc((size_t)size * size, 4), *mask = calloc((size_t)size * size, 1);
    HRESULT hr = pixels && mask ? IWICImagingFactory_CreateBitmapScaler(wic, &small) : E_OUTOFMEMORY;
    if (SUCCEEDED(hr)) hr = IWICBitmapScaler_Initialize(small, picture, (UINT)size, (UINT)size, WICBitmapInterpolationModeFant);
    if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateFormatConverter(wic, &plain);
    if (SUCCEEDED(hr)) hr = IWICFormatConverter_Initialize(plain, (IWICBitmapSource *)small, &GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, NULL, 0.0, WICBitmapPaletteTypeCustom);
    if (SUCCEEDED(hr)) hr = IWICFormatConverter_CopyPixels(plain, NULL, (UINT)size * 4, (UINT)size * (UINT)size * 4, pixels);
    ICONINFO about = {.fIcon = TRUE};
    HICON icon = NULL;
    if (SUCCEEDED(hr)) {
        about.hbmColor = CreateBitmap(size, size, 1, 32, pixels);
        about.hbmMask = CreateBitmap(size, size, 1, 1, mask);
        icon = CreateIconIndirect(&about);
        DeleteObject(about.hbmColor);
        DeleteObject(about.hbmMask);
    }
    RELEASE(plain);
    RELEASE(small);
    free(pixels);
    free(mask);
    return icon;
}

void viz_wear_icon(void) {
    static const uint8_t picture[] = {
#embed "../icon.png"
    };
    // Opened from Explorer, the console is ours alone and only in the way.
    DWORD others[2];
    if (GetConsoleProcessList(others, 2) == 1) FreeConsole();
    HWND window = app_window();
    IWICImagingFactory *wic = NULL;
    IWICStream *stream = NULL;
    IWICBitmapDecoder *decoder = NULL;
    IWICBitmapFrameDecode *frame = NULL;
    HRESULT hr = window ? CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&wic) : E_FAIL;
    if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateStream(wic, &stream);
    if (SUCCEEDED(hr)) hr = IWICStream_InitializeFromMemory(stream, (BYTE *)picture, sizeof picture);
    if (SUCCEEDED(hr)) hr = IWICImagingFactory_CreateDecoderFromStream(wic, (IStream *)stream, NULL, WICDecodeMetadataCacheOnDemand, &decoder);
    if (SUCCEEDED(hr)) hr = IWICBitmapDecoder_GetFrame(decoder, 0, &frame);
    if (SUCCEEDED(hr)) {
        const UINT dpi = GetDpiForWindow(window);
        HICON large = make_icon(wic, (IWICBitmapSource *)frame, GetSystemMetricsForDpi(SM_CXICON, dpi)), small = make_icon(wic, (IWICBitmapSource *)frame, GetSystemMetricsForDpi(SM_CXSMICON, dpi));
        if (large) SendMessageW(window, WM_SETICON, ICON_BIG, (LPARAM)large);
        if (small) SendMessageW(window, WM_SETICON, ICON_SMALL, (LPARAM)small);
    }
    RELEASE(frame);
    RELEASE(decoder);
    RELEASE(stream);
    RELEASE(wic);
}

// Windows zooms a window by its title bar itself.
void viz_mind_title_bar(void) {}

// --- Hands --------------------------------------------------------------------------------

static HCURSOR hand; // over the window now, or NULL for the one `ui` chose

typedef struct { float x0, y0, x1, y1, r; } Finger;

// How far a point is from a stroke, below 0 inside it.
static float outside(const Finger *f, float x, float y) {
    const float dx = f->x1 - f->x0, dy = f->y1 - f->y0;
    const float along = fminf(fmaxf(((x - f->x0) * dx + (y - f->y0) * dy) / (dx * dx + dy * dy), 0.0f), 1.0f);
    return hypotf(x - f->x0 - along * dx, y - f->y0 - along * dy) - f->r;
}

// Windows has no such cursors, so they are drawn: white strokes with a dark rim, on a field of 32 by 32. The rim fills
// the gaps between the fingers.
static HCURSOR draw_hand(bool closed, int size) {
    static const Finger hands[2][7] = {
        {{10.2f, 8.5f, 12.0f, 17.0f, 1.6f}, {14.6f, 6.2f, 15.0f, 17.0f, 1.6f}, {19.0f, 6.8f, 18.6f, 17.0f, 1.6f}, {23.2f, 10.0f, 22.0f, 18.0f, 1.5f},
         {6.6f, 16.6f, 11.6f, 22.0f, 1.7f}, {13.8f, 19.6f, 20.2f, 19.6f, 3.2f}, {15.0f, 22.6f, 19.2f, 22.6f, 3.4f}},
        {{10.8f, 13.2f, 11.6f, 17.0f, 1.6f}, {14.8f, 12.0f, 15.0f, 17.0f, 1.6f}, {18.9f, 12.2f, 18.7f, 17.0f, 1.6f}, {22.6f, 13.6f, 22.0f, 18.0f, 1.5f},
         {8.8f, 18.0f, 11.8f, 21.4f, 1.7f}, {13.8f, 19.6f, 20.2f, 19.6f, 3.2f}, {15.0f, 22.6f, 19.2f, 22.6f, 3.4f}},
    };
    uint8_t *pixels = calloc((size_t)size * size, 4), *mask = calloc((size_t)size * size, 1);
    HCURSOR cursor = NULL;
    if (pixels && mask) {
        const float scale = (float)size / 32.0f;
        for (int i = 0; i < size * size; i++) {
            const float x = ((float)(i % size) + 0.5f) / scale, y = ((float)(i / size) + 0.5f) / scale;
            float away = 99.0f;
            for (size_t f = 0; f < COUNT(hands[0]); f++) away = fminf(away, outside(&hands[closed][f], x, y));
            const float white = fminf(fmaxf(0.5f - away * scale, 0.0f), 1.0f), all = fminf(fmaxf(0.5f - (away - 1.2f) * scale, 0.0f), 1.0f);
            const uint8_t light = (uint8_t)(all > 0.0f ? white / all * 255.0f : 0.0f);
            memcpy(pixels + i * 4, (uint8_t[4]){light, light, light, (uint8_t)(all * 255.0f)}, 4);
        }
        ICONINFO about = {.fIcon = FALSE, .xHotspot = (DWORD)size / 2, .yHotspot = (DWORD)size / 2};
        about.hbmColor = CreateBitmap(size, size, 1, 32, pixels);
        about.hbmMask = CreateBitmap(size, size, 1, 1, mask);
        cursor = CreateIconIndirect(&about);
        DeleteObject(about.hbmColor);
        DeleteObject(about.hbmMask);
    }
    free(pixels);
    free(mask);
    return cursor;
}

void viz_show_hand(uint32_t which) {
    static HCURSOR drawn[2];
    static int drawn_size;
    static uint32_t shown;
    HWND window = app_window();
    if (!window) return;
    const int size = GetSystemMetricsForDpi(SM_CXCURSOR, GetDpiForWindow(window));
    if (which == shown && (which == 0 || size == drawn_size)) return;
    shown = which;
    HCURSOR old[2] = {0};
    if (which != 0 && size != drawn_size) {
        for (int i = 0; i < 2; i++) {
            old[i] = drawn[i];
            drawn[i] = draw_hand(i == 1, size);
        }
        drawn_size = size;
    }
    hand = which ? drawn[which - 1] : NULL;
    // Windows only asks for the pointer again when the mouse moves.
    POINT at;
    if (GetCursorPos(&at) && (GetCapture() == window || WindowFromPoint(at) == window)) SendMessageW(window, WM_SETCURSOR, (WPARAM)window, MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
    for (int i = 0; i < 2; i++) if (old[i]) DestroyCursor(old[i]);
}

// --- Menu ---------------------------------------------------------------------------------

// Blood's `ui` asks for windows without a surface of their own, as it brings its pictures itself. Windows then has
// nothing to paint a menu bar on. The program calls CreateWindowExW through this pointer, which the linker takes
// from here before it looks in user32, so the window gets its surface after all.
static HWND WINAPI create_window(DWORD more, LPCWSTR class_name, LPCWSTR title, DWORD style, int x, int y, int w, int h, HWND parent, HMENU menu, HINSTANCE program, void *data) {
    static typeof(&create_window) real;
    if (!real) real = (typeof(real))(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "CreateWindowExW");
    return real(more & ~(DWORD)WS_EX_NOREDIRECTIONBITMAP, class_name, title, style, x, y, w, h, parent, menu, program, data);
}
typeof(&create_window) __imp_CreateWindowExW = create_window;

static HMENU bar, recents;
static uint64_t picked; // main thread only, like the menu itself
static WNDPROC below; // the window's own

// The menu's shortcuts, before the window's own keys.
static uint64_t shortcut(WPARAM key) {
    if (GetKeyState(VK_CONTROL) >= 0 || GetKeyState(VK_MENU) < 0) return 0;
    const bool shift = GetKeyState(VK_SHIFT) < 0;
    if (key == 'S') return shift ? VIZ_MENU_SAVE_AS : VIZ_MENU_SAVE;
    return shift ? 0 : key == 'N' ? VIZ_MENU_NEW : key == 'O' ? VIZ_MENU_OPEN : 0;
}

// Windows only has light menu bars. These are the messages with which it asks a window to draw one otherwise. They are
// in no header, but programs with dark menu bars have used them since Windows Vista. Without them the bar is light.
enum { DRAW_BAR = 0x91, DRAW_BAR_ITEM = 0x92 };
typedef struct { HMENU menu; HDC dc; DWORD flags; } BarDrawing;
typedef struct { DRAWITEMSTRUCT item; BarDrawing bar; int position; } BarItemDrawing;

// As in `ui.Theme.dark()`.
static const COLORREF BACK = RGB(0x11, 0x11, 0x13), LIT = RGB(0x2d, 0x2d, 0x31), TEXT = RGB(0xf4, 0xf4, 0xf5), QUIET = RGB(0xa1, 0xa1, 0xaa);

// Draws a part of the window's frame in one colour, with a word in the middle if there is one. The frame is see-through
// where plain drawing leaves no opacity, hence the detour.
static void draw_bar_part(HDC target, const RECT *at, COLORREF back, COLORREF color, const wchar_t *word, UINT flags) {
    HDC dc;
    HPAINTBUFFER buffer = BeginBufferedPaint(target, at, BPBF_TOPDOWNDIB, NULL, &dc);
    if (!buffer) return;
    SetDCBrushColor(dc, back);
    FillRect(dc, at, GetStockObject(DC_BRUSH));
    if (word) {
        RECT room = *at;
        HGDIOBJ before = SelectObject(dc, GetCurrentObject(target, OBJ_FONT));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, color);
        DrawTextW(dc, word, -1, &room, DT_CENTER | DT_VCENTER | DT_SINGLELINE | flags);
        SelectObject(dc, before);
    }
    BufferedPaintSetAlpha(buffer, NULL, 255);
    EndBufferedPaint(buffer, TRUE);
}

static void draw_bar(HWND window, HDC dc) {
    MENUBARINFO about = {.cbSize = sizeof about};
    RECT whole;
    if (!GetMenuBarInfo(window, OBJID_MENU, 0, &about) || !GetWindowRect(window, &whole)) return;
    OffsetRect(&about.rcBar, -whole.left, -whole.top);
    draw_bar_part(dc, &about.rcBar, BACK, 0, NULL, 0);
}

static void draw_bar_item(const BarItemDrawing *d) {
    wchar_t word[64];
    if (!GetMenuStringW(d->bar.menu, (UINT)d->position, word, COUNT(word), MF_BYPOSITION)) return;
    const UINT state = d->item.itemState;
    draw_bar_part(d->bar.dc, &d->item.rcItem, state & (ODS_HOTLIGHT | ODS_SELECTED) ? LIT : BACK, state & ODS_INACTIVE ? QUIET : TEXT, word, state & ODS_NOACCEL ? DT_HIDEPREFIX : 0);
}

// Windows draws a light line between the bar and the window's content.
static void cover_line(HWND window) {
    RECT inside, whole;
    if (!GetMenu(window) || !GetClientRect(window, &inside) || !GetWindowRect(window, &whole)) return;
    MapWindowPoints(window, NULL, (POINT *)&inside, 2);
    OffsetRect(&inside, -whole.left, -whole.top);
    inside.bottom = inside.top--;
    HDC dc = GetWindowDC(window);
    draw_bar_part(dc, &inside, BACK, 0, NULL, 0);
    ReleaseDC(window, dc);
}

static LRESULT CALLBACK with_menu(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_KEYDOWN && !(l & 1 << 30)) { // once, however long it is held
        const uint64_t wanted = shortcut(w);
        if (wanted) {
            picked = wanted;
            return 0;
        }
    }
    switch (message) {
    case WM_SETCURSOR:
        if (!hand || LOWORD(l) != HTCLIENT) break;
        SetCursor(hand);
        return TRUE;
    case DRAW_BAR: draw_bar(window, ((const BarDrawing *)l)->dc); return 0;
    case DRAW_BAR_ITEM: draw_bar_item((const BarItemDrawing *)l); return 0;
    // Full screen, the window has no title, and no menu bar either.
    case WM_STYLECHANGED:
        if (w == (WPARAM)GWL_STYLE) SetMenu(window, (((const STYLESTRUCT *)l)->styleNew & WS_CAPTION) == WS_CAPTION ? bar : NULL);
        break;
    case WM_COMMAND:
        if (l != 0 || HIWORD(w) != 0) break;
        picked = LOWORD(w);
        return 0;
    // `ui` knows of no menu and keeps these to itself: Alt on its own, and Alt with the menu's letter.
    case WM_SYSCOMMAND:
        if ((w & 0xFFF0) == SC_KEYMENU) return DefWindowProcW(window, message, w, l);
        break;
    case WM_SYSCHAR:
        if (w == 'f' || w == 'F') return DefWindowProcW(window, message, w, l);
        break;
    }
    const LRESULT result = CallWindowProcW(below, window, message, w, l);
    if (message == WM_NCPAINT || message == WM_NCACTIVATE) cover_line(window);
    return result;
}

// Menus are light until a program asks for dark ones, which go with this window. The calls have no names, only these
// numbers, and may be missing.
static void darken_menus(void) {
    enum { SET_APP_MODE = 135, FLUSH_MENUS = 136, FORCE_DARK = 2 };
    HMODULE themes = LoadLibraryExW(L"uxtheme.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!themes) return;
    int (WINAPI *set_mode)(int) = (int (WINAPI *)(int))(void *)GetProcAddress(themes, MAKEINTRESOURCEA(SET_APP_MODE));
    void (WINAPI *flush)(void) = (void (WINAPI *)(void))(void *)GetProcAddress(themes, MAKEINTRESOURCEA(FLUSH_MENUS));
    if (!set_mode || !flush) return;
    set_mode(FORCE_DARK);
    flush();
}

void viz_menu_make(void) {
    HWND window = app_window();
    if (bar || !window) return;
    darken_menus();
    bar = CreateMenu();
    HMENU file_menu = CreatePopupMenu();
    recents = CreatePopupMenu();
    AppendMenuW(file_menu, MF_STRING, VIZ_MENU_NEW, L"&New Project…\tCtrl+N");
    AppendMenuW(file_menu, MF_STRING, VIZ_MENU_OPEN, L"&Open…\tCtrl+O");
    AppendMenuW(file_menu, MF_POPUP, (UINT_PTR)recents, L"Open &Recent");
    AppendMenuW(file_menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(file_menu, MF_STRING, VIZ_MENU_SAVE, L"&Save\tCtrl+S");
    AppendMenuW(file_menu, MF_STRING, VIZ_MENU_SAVE_AS, L"Save &As…\tCtrl+Shift+S");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)file_menu, L"&File");
    viz_menu_recent(NULL, 0);
    below = (WNDPROC)SetWindowLongPtrW(window, GWLP_WNDPROC, (LONG_PTR)with_menu);
    SetMenu(window, bar);
}

void viz_menu_recent(const uint8_t *paths, size_t len) {
    enum { MOST = 32 };
    if (!recents) return;
    while (DeleteMenu(recents, 0, MF_BYPOSITION)) {}
    wchar_t *all = wide(paths, len), *rest = all, *names[MOST], *folders[MOST];
    UINT count = 0;
    for (wchar_t *line; all && count < MOST && (line = wcstok_s(rest, L"\n", &rest));) {
        wchar_t whole[1024];
        // The folder's own name, to tell two of one name apart.
        const DWORD room = GetFullPathNameW(line, COUNT(whole), whole, NULL);
        if (room > 0 && room < COUNT(whole)) PathRemoveFileSpecW(whole);
        else whole[0] = 0;
        names[count] = _wcsdup(PathFindFileNameW(line));
        folders[count] = _wcsdup(PathFindFileNameW(whole));
        PathRemoveExtensionW(names[count++]);
    }
    for (UINT i = 0; i < count; i++) {
        bool twice = false;
        for (UINT k = 0; k < count; k++) twice |= k != i && _wcsicmp(names[k], names[i]) == 0;
        // In a menu an `&` underlines what follows, and two are one.
        wchar_t title[600];
        size_t used = 0;
        for (const wchar_t *part = names[i]; part; part = part == names[i] && twice ? folders[i] : NULL) {
            if (part != names[i]) for (const wchar_t *c = L" — "; *c; c++) title[used++] = *c;
            for (const wchar_t *c = part; *c && used < COUNT(title) - 8; c++) {
                if (*c == L'&') title[used++] = L'&';
                title[used++] = *c;
            }
        }
        title[used] = 0;
        AppendMenuW(recents, MF_STRING, VIZ_MENU_RECENT + i, title);
    }
    for (UINT i = 0; i < count; i++) {
        free(names[i]);
        free(folders[i]);
    }
    free(all);
    if (count > 0) AppendMenuW(recents, MF_SEPARATOR, 0, NULL);
    AppendMenuW(recents, count > 0 ? MF_STRING : MF_STRING | MF_GRAYED, VIZ_MENU_CLEAR, L"&Clear Menu");
}

uint64_t viz_menu_take(void) {
    uint64_t one = picked;
    picked = 0;
    return one;
}

// --- Files --------------------------------------------------------------------------------

// Paths go to Blood with `/`, which Windows takes as well.
static uint64_t give_path(const wchar_t *path, uint8_t *out, size_t cap) {
    char *text = narrow(path);
    if (!text) return 0;
    for (char *c = text; *c; c++) if (*c == '\\') *c = '/';
    const size_t len = strlen(text);
    if (len <= cap) memcpy(out, text, len);
    free(text);
    return len <= cap ? len : 0;
}

uint64_t viz_ask_file(uint32_t what, const uint8_t *title, size_t title_len, const uint8_t *folder, size_t folder_len, uint8_t *out, size_t cap) {
    static const COMDLG_FILTERSPEC kinds[] = {
        [VIZ_OPEN_PROJECT] = {L"Projects", L"*.json"}, [VIZ_SAVE_PROJECT] = {L"Projects", L"*.json"},
        [VIZ_PICK_IMAGE] = {L"Images", L"*.png;*.jpg;*.jpeg;*.jfif;*.gif;*.bmp;*.tif;*.tiff;*.webp;*.heic;*.heif;*.avif;*.ico;*.dds;*.jxr"},
        [VIZ_PICK_VIDEO] = {L"Videos", L"*.mp4;*.m4v;*.mov;*.mkv;*.webm;*.avi;*.wmv;*.mpg;*.mpeg;*.ts;*.m2ts;*.3gp"},
        [VIZ_PICK_FOLDER] = {0},
        [VIZ_PICK_SHADER] = {L"All files", L"*.*"}, // people save them under any extension
        [VIZ_PICK_MODEL] = {L"3D models", L"*.obj;*.stl;*.ply"},
    };
    const bool saving = what == VIZ_SAVE_PROJECT;
    IFileDialog *dialog = NULL;
    HRESULT hr = CoCreateInstance(saving ? &CLSID_FileSaveDialog : &CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileDialog, (void **)&dialog);
    if (FAILED(hr) || what >= COUNT(kinds)) {
        RELEASE(dialog);
        return 0;
    }
    FILEOPENDIALOGOPTIONS options = 0;
    IFileDialog_GetOptions(dialog, &options);
    // It would change the folder all relative paths start from.
    IFileDialog_SetOptions(dialog, options | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | (what == VIZ_PICK_FOLDER ? FOS_PICKFOLDERS : 0));
    wchar_t *words = wide(title, title_len), *start = folder_len ? whole_path(folder, folder_len) : NULL;
    if (words) IFileDialog_SetTitle(dialog, words);
    if (kinds[what].pszSpec) IFileDialog_SetFileTypes(dialog, 1, &kinds[what]);
    if (saving) {
        IFileDialog_SetFileName(dialog, L"Untitled");
        IFileDialog_SetDefaultExtension(dialog, L"json");
    }
    IShellItem *item = NULL;
    if (start && SUCCEEDED(SHCreateItemFromParsingName(start, NULL, &IID_IShellItem, (void **)&item))) IFileDialog_SetFolder(dialog, item);
    RELEASE(item);
    uint64_t len = 0;
    wchar_t *path = NULL;
    if (SUCCEEDED(IFileDialog_Show(dialog, app_window())) && SUCCEEDED(IFileDialog_GetResult(dialog, &item)) && SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &path))) len = give_path(path, out, cap);
    CoTaskMemFree(path);
    RELEASE(item);
    RELEASE(dialog);
    free(words);
    free(start);
    return len;
}

uint64_t viz_program(uint8_t *out, size_t cap) {
    wchar_t path[4096];
    const DWORD len = GetModuleFileNameW(NULL, path, COUNT(path));
    return len > 0 && len < COUNT(path) ? give_path(path, out, cap) : 0;
}

uint64_t viz_enter_folder(const uint8_t *path, size_t path_len) {
    wchar_t *folder = whole_path(path, path_len);
    if (!folder) return 0;
    const bool ok = SetCurrentDirectoryW(folder);
    if (!ok) viz_fail("could not enter the project folder: %s", what_failed(HRESULT_FROM_WIN32(GetLastError())));
    free(folder);
    return ok;
}

// --- Clipboard ----------------------------------------------------------------------------

// Another program may have it open for a moment.
static bool open_clipboard(void) {
    for (int i = 0; i < 10; i++, Sleep(5)) if (OpenClipboard(app_window())) return true;
    return false;
}

void viz_clipboard_write(const uint8_t *text, size_t len) {
    wchar_t *words = wide(text, len);
    if (words && open_clipboard()) {
        const size_t bytes = (wcslen(words) + 1) * sizeof *words;
        HGLOBAL given = GlobalAlloc(GMEM_MOVEABLE, bytes);
        void *to = given ? GlobalLock(given) : NULL;
        if (to) {
            memcpy(to, words, bytes);
            GlobalUnlock(given);
            EmptyClipboard();
            if (SetClipboardData(CF_UNICODETEXT, given)) given = NULL; // Windows owns it now
        }
        if (given) GlobalFree(given);
        CloseClipboard();
    }
    free(words);
}

uint64_t viz_clipboard_read(uint8_t *out, size_t cap) {
    size_t len = 0;
    if (!open_clipboard()) return 0;
    HANDLE held = GetClipboardData(CF_UNICODETEXT);
    const wchar_t *words = held ? GlobalLock(held) : NULL;
    char *text = words ? narrow(words) : NULL;
    if (words) GlobalUnlock(held);
    CloseClipboard();
    if (text && (len = strlen(text)) <= cap) memcpy(out, text, len);
    free(text);
    return len;
}

// --- Loop ---------------------------------------------------------------------------------

void viz_pump(uint32_t milliseconds) {
    const double until = seconds_now() + milliseconds / 1000.0;
    for (;;) {
        MSG message;
        while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        const double left = until - seconds_now();
        if (left <= 0.0) return;
        MsgWaitForMultipleObjects(0, NULL, FALSE, (DWORD)(left * 1000.0) + 1, QS_ALLINPUT);
    }
}

// Touchpads send a pinch as the wheel with Ctrl held, which the canvas zooms by already.
uint64_t viz_take_pinch(float *out, size_t cap) { return 0; }

// Only macOS needs a helper to hold its MIDI service.
void viz_midi_hold(void) {}
