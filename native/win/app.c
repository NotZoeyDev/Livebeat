// What the app needs from Windows around its window: the menus, its icon, file windows, the clipboard, and what
// a program needs to know to run itself. The twin of ../mac/menu.m and of the ends of ../mac/engine.m and ../mac/agent.m.
#include "win.h"

#include <commctrl.h>
#include <ctype.h>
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

static HMENU bar, recents, examples;
static uint64_t picked; // main thread only, like the menu itself
static WNDPROC below; // the window's own

// The menu's shortcuts, before the window's own keys.
static uint64_t shortcut(WPARAM key) {
    if (GetKeyState(VK_CONTROL) >= 0 || GetKeyState(VK_MENU) < 0) return 0;
    const bool shift = GetKeyState(VK_SHIFT) < 0;
    if (key == 'S') return shift ? VIZ_MENU_SAVE_AS : VIZ_MENU_SAVE;
    if (shift) return 0;
    switch (key) {
    case 'N': return VIZ_MENU_NEW;
    case 'O': return VIZ_MENU_OPEN;
    case 'T': return VIZ_MENU_NEW_SCENE;
    case 'W': return VIZ_MENU_DELETE_SCENE;
    case VK_OEM_COMMA: return VIZ_MENU_SETTINGS;
    default: return 0;
    }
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

// The letters the menus open by, with Alt.
static bool opens_menu(WPARAM letter) { return letter && letter < 128 && strchr("fensvx", tolower((int)letter)); }

static LRESULT CALLBACK with_menu(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_KEYDOWN && !(l & 1 << 30)) { // once, however long it is held
        const uint64_t wanted = shortcut(w);
        if (wanted) {
            picked = wanted;
            return 0;
        }
    }
    switch (message) {
    case DRAW_BAR: draw_bar(window, ((const BarDrawing *)l)->dc); return 0;
    case DRAW_BAR_ITEM: draw_bar_item((const BarItemDrawing *)l); return 0;
    // Full screen, the window has no title, and no menu bar either.
    case WM_STYLECHANGED:
        if (w == (WPARAM)GWL_STYLE) SetMenu(window, (((const STYLESTRUCT *)l)->styleNew & WS_CAPTION) == WS_CAPTION ? bar : NULL);
        break;
    case WM_COMMAND:
        if (l != 0 || HIWORD(w) != 0) break;
        // These two the window does itself.
        if (LOWORD(w) == VIZ_MENU_EXIT) PostMessageW(window, WM_CLOSE, 0, 0);
        else if (LOWORD(w) == VIZ_MENU_FULL_SCREEN) {
            PostMessageW(window, WM_KEYDOWN, VK_F11, 1);
            PostMessageW(window, WM_KEYUP, VK_F11, (LPARAM)0xC0000001);
        } else picked = LOWORD(w);
        return 0;
    // `ui` knows of no menu and keeps these to itself: Alt on its own, and Alt with a menu's letter.
    case WM_SYSCOMMAND:
        if ((w & 0xFFF0) == SC_KEYMENU) return DefWindowProcW(window, message, w, l);
        break;
    case WM_SYSCHAR:
        if (opens_menu(w)) return DefWindowProcW(window, message, w, l);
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

typedef struct { UINT item; const wchar_t *title; } MenuLine; // without a title it is a line between the others

static HMENU add_menu(const wchar_t *title, const MenuLine *lines, size_t count) {
    HMENU menu = CreatePopupMenu();
    for (size_t i = 0; i < count; i++) AppendMenuW(menu, lines[i].title ? MF_STRING : MF_SEPARATOR, lines[i].item, lines[i].title);
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)menu, title);
    return menu;
}

void viz_menu_state(uint64_t off, uint64_t on) {
    static uint64_t was_off, was_on;
    if (!bar) return;
    for (UINT i = 1; i < VIZ_MENU_COUNT; i++) {
        const uint64_t bit = 1ull << i;
        if ((off ^ was_off) & bit) EnableMenuItem(bar, i, off & bit ? MF_GRAYED : MF_ENABLED);
        if (!((on ^ was_on) & bit)) continue;
        if (i == VIZ_MENU_PREVIEW) ModifyMenuW(bar, i, MF_STRING, i, on & bit ? L"Close &Preview" : L"Open &Preview");
        else CheckMenuItem(bar, i, on & bit ? MF_CHECKED : MF_UNCHECKED);
    }
    was_off = off;
    was_on = on;
}

// The keys are only written here: those of files and scenes are in `shortcut`, the others in `draw_desk`.
void viz_menu_make(void) {
    static const MenuLine file[] = {
        {VIZ_MENU_NEW, L"&New Project…\tCtrl+N"}, {VIZ_MENU_OPEN, L"&Open…\tCtrl+O"},
        {VIZ_MENU_SAVE, L"&Save\tCtrl+S"}, {VIZ_MENU_SAVE_AS, L"Save &As…\tCtrl+Shift+S"}, {0},
        {VIZ_MENU_SETTINGS, L"Se&ttings…\tCtrl+,"}, {VIZ_MENU_HELP, L"Short&cuts\tF1"}, {VIZ_MENU_EXIT, L"E&xit\tAlt+F4"},
    };
    static const MenuLine edit[] = {
        {VIZ_MENU_UNDO, L"&Undo\tCtrl+Z"}, {VIZ_MENU_REDO, L"&Redo\tCtrl+Shift+Z"}, {0},
        {VIZ_MENU_CUT, L"Cu&t\tCtrl+X"}, {VIZ_MENU_COPY, L"&Copy\tCtrl+C"}, {VIZ_MENU_PASTE, L"&Paste\tCtrl+V"},
        {VIZ_MENU_DUPLICATE, L"&Duplicate\tCtrl+D"}, {VIZ_MENU_DELETE, L"De&lete\tDel"}, {VIZ_MENU_SELECT_ALL, L"Select &All\tCtrl+A"},
    };
    static const MenuLine nodes[] = {
        {VIZ_MENU_GROUP, L"&Group\tCtrl+G"}, {VIZ_MENU_UNGROUP, L"U&ngroup\tCtrl+Shift+G"}, {VIZ_MENU_FRAME, L"&Frame\tCtrl+R"}, {VIZ_MENU_SKIP, L"&Skip\tCtrl+B"}, {0},
        {VIZ_MENU_TIDY, L"&Tidy Up\tCtrl+L"}, {VIZ_MENU_TIDY_SELECTION, L"Tidy Up S&election\tCtrl+Shift+L"},
        {VIZ_MENU_MINIMIZE, L"&Minimize Selection\tCtrl+E"}, {VIZ_MENU_EXPAND, L"E&xpand Selection\tCtrl+Shift+E"},
        {VIZ_MENU_MINIMIZE_ALL, L"Minimize &All"}, {VIZ_MENU_EXPAND_ALL, L"Expan&d All"}, {0},
        {VIZ_MENU_RELOAD, L"&Reload Nodes"},
    };
    static const MenuLine scenes[] = {
        {VIZ_MENU_NEW_SCENE, L"&New Scene\tCtrl+T"}, {VIZ_MENU_COPY_SCENE, L"D&uplicate Scene"}, {VIZ_MENU_DELETE_SCENE, L"&Delete Scene\tCtrl+W"},
        {VIZ_MENU_SCENE_LEFT, L"Move &Left"}, {VIZ_MENU_SCENE_RIGHT, L"Move &Right"}, {0},
        {VIZ_MENU_CUE, L"&Cue"}, {VIZ_MENU_GO_LIVE, L"&Go Live\tCtrl+Enter"}, {VIZ_MENU_AUTO, L"Change &Automatically"},
    };
    static const MenuLine view[] = {
        {VIZ_MENU_VJ, L"&VJ Mode\tCtrl+J"}, {VIZ_MENU_PREVIEW, L"Open &Preview"}, {VIZ_MENU_FULL_SCREEN, L"&Full Screen\tF11"}, {0},
        {VIZ_MENU_LEFT_BAR, L"&Left Side Bar"}, {VIZ_MENU_RIGHT_BAR, L"Ri&ght Side Bar"}, {VIZ_MENU_ONLY_CANVAS, L"Only the &Canvas\tCtrl+Shift+F"}, {0},
        {VIZ_MENU_ZOOM_IN, L"Zoom &In\tCtrl+="}, {VIZ_MENU_ZOOM_OUT, L"Zoom &Out\tCtrl+-"}, {VIZ_MENU_FIT, L"Fit &Everything\tCtrl+0"},
    };
    HWND window = app_window();
    if (bar || !window) return;
    darken_menus();
    bar = CreateMenu();
    recents = CreatePopupMenu();
    InsertMenuW(add_menu(L"&File", file, COUNT(file)), 2, MF_BYPOSITION | MF_POPUP, (UINT_PTR)recents, L"Open &Recent");
    add_menu(L"&Edit", edit, COUNT(edit));
    add_menu(L"&Nodes", nodes, COUNT(nodes));
    add_menu(L"&Scenes", scenes, COUNT(scenes));
    add_menu(L"&View", view, COUNT(view));
    examples = add_menu(L"E&xamples", NULL, 0);
    viz_menu_recent(NULL, 0);
    below = (WNDPROC)SetWindowLongPtrW(window, GWLP_WNDPROC, (LONG_PTR)with_menu);
    SetMenu(window, bar);
}

// In a menu an `&` underlines what follows, and two are one. Returns how long the title is now.
static size_t add_name(wchar_t *title, size_t used, size_t cap, const wchar_t *name) {
    for (const wchar_t *c = name; *c && used + 2 < cap; c++) {
        if (*c == L'&') title[used++] = L'&';
        title[used++] = *c;
    }
    title[used] = 0;
    return used;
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
        wchar_t title[600];
        size_t used = add_name(title, 0, COUNT(title), names[i]);
        if (twice) {
            used = add_name(title, used, COUNT(title), L" — ");
            add_name(title, used, COUNT(title), folders[i]);
        }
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

void viz_menu_examples(const uint8_t *names, size_t len) {
    if (!examples) return;
    while (DeleteMenu(examples, 0, MF_BYPOSITION)) {}
    wchar_t *all = wide(names, len), *rest = all;
    UINT count = 0;
    for (wchar_t *line; all && (line = wcstok_s(rest, L"\n", &rest));) {
        wchar_t title[600];
        add_name(title, 0, COUNT(title), line);
        AppendMenuW(examples, MF_STRING, VIZ_MENU_EXAMPLE + count++, title);
    }
    free(all);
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
        [VIZ_PICK_MODEL] = {L"3D models", L"*.fbx;*.gltf;*.glb;*.obj;*.stl;*.ply"},
        [VIZ_PICK_FONT] = {L"Fonts", L"*.ttf;*.otf;*.ttc"},
        [VIZ_PICK_MOVES] = {L"Movements", L"*.anim;*.fbx;*.glb;*.gltf"},
        [VIZ_PICK_SOUND] = {L"Audio files", L"*.mp3;*.m4a;*.aac;*.wav;*.flac;*.wma;*.mp4"},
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

// Programs get the controls of Windows 95 unless they ask for newer ones in a file built into them, which Blood does
// not. Windows' own shell has such a file, and a program may borrow it for a while.
static bool borrow_new_controls(ULONG_PTR *borrowed) {
    static HANDLE newer;
    wchar_t folder[MAX_PATH];
    if (!newer) {
        GetSystemDirectoryW(folder, COUNT(folder));
        newer = CreateActCtxW(&(ACTCTXW){.cbSize = sizeof(ACTCTXW), .dwFlags = ACTCTX_FLAG_RESOURCE_NAME_VALID | ACTCTX_FLAG_ASSEMBLY_DIRECTORY_VALID, .lpSource = L"shell32.dll", .lpAssemblyDirectory = folder, .lpResourceName = MAKEINTRESOURCEW(124)});
    }
    return newer != INVALID_HANDLE_VALUE && ActivateActCtx(newer, borrowed);
}

uint64_t viz_ask(const uint8_t *question, size_t question_len, const uint8_t *more, size_t more_len, const uint8_t *yes, size_t yes_len, const uint8_t *no, size_t no_len) {
    wchar_t *asked = wide(question, question_len), *rest = wide(more, more_len), *yes_word = wide(yes, yes_len), *no_word = wide(no, no_len);
    const TASKDIALOG_BUTTON buttons[] = {{IDYES, yes_word}, {IDNO, no_word}};
    const TASKDIALOGCONFIG look = {
        .cbSize = sizeof look, .hwndParent = app_window(), .dwFlags = TDF_POSITION_RELATIVE_TO_WINDOW | TDF_ALLOW_DIALOG_CANCELLATION,
        .dwCommonButtons = TDCBF_CANCEL_BUTTON, .pszWindowTitle = L"Livebeat", .pszMainInstruction = asked, .pszContent = rest,
        .cButtons = no_len > 0 ? 2 : 1, .pButtons = buttons, .nDefaultButton = IDYES,
    };
    int answer = IDCANCEL;
    bool shown = false;
    ULONG_PTR borrowed;
    if (borrow_new_controls(&borrowed)) {
        HMODULE controls = LoadLibraryW(L"comctl32.dll");
        typeof(&TaskDialogIndirect) show = controls ? (typeof(show))(void *)GetProcAddress(controls, "TaskDialogIndirect") : NULL;
        shown = show && SUCCEEDED(show(&look, &answer, NULL, NULL));
        if (controls) FreeLibrary(controls);
        DeactivateActCtx(0, borrowed);
    }
    // Without an answer the app could never close.
    if (!shown) answer = MessageBoxW(app_window(), asked, L"Livebeat", no_len > 0 ? MB_YESNOCANCEL : MB_OKCANCEL);
    free(asked);
    free(rest);
    free(yes_word);
    free(no_word);
    return answer == IDYES || answer == IDOK ? 1 : answer == IDNO ? 2 : 0;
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

void viz_show_link(const uint8_t *link, size_t len) {
    wchar_t *asked = wide(link, len), whole[1024];
    const wchar_t *to = asked;
    // The shell looks for folders beside the program and not in the app's own.
    if (asked && wcsncmp(asked, L"https://", 8) != 0) to = GetFullPathNameW(asked, COUNT(whole), whole, NULL) - 1 < COUNT(whole) - 1 ? whole : NULL;
    if (to) ShellExecuteW(app_window(), L"open", to, NULL, NULL, SW_SHOWNORMAL);
    free(asked);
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
