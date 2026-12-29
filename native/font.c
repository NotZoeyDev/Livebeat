// Fonts for the Text node, the same on every system: reads the file, measures lines, and draws the letters a text uses
// into one picture. Each system only finds a font by its name; see viz_font_find in viz.h. Window thread only.
#define _CRT_SECURE_NO_WARNINGS // for _wfopen
#include "viz.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define strdup _strdup
#define same_text _stricmp
#else
#include <strings.h>
#define same_text strcasecmp
#endif

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"

enum { FONTS = 24, MOST_LETTERS = 1024, LARGEST_CELL = 512, LARGEST_PICTURE = 4096 };
// How a letter lies in its cell, in sizes of the font: the cell's side, and its middle above the line. The twins of
// CELL and MIDDLE in lettering.blood.
static const double CELL = 1.6, MIDDLE = 0.36;

typedef struct {
    char *name;
    uint32_t style;
    uint8_t *data; // none when there is no such font, so it is not looked for again
    stbtt_fontinfo info;
    uint64_t used;
} Font;
static Font fonts[FONTS];
static uint64_t uses;

// Where letters come from that a font lacks, first to last.
static const char *const others[] = {
#ifdef _WIN32
    "Segoe UI", "Yu Gothic", "Malgun Gothic", "Microsoft YaHei", "Segoe UI Symbol",
#elifdef __APPLE__
    "Helvetica Neue", "Hiragino Sans", "Apple SD Gothic Neo", "PingFang SC", "Apple Symbols",
#else
    "DejaVu Sans", "Noto Sans", "Noto Sans CJK JP", "Noto Sans Symbols",
#endif
};

static bool is_file(const char *name) {
    const char *end = strrchr(name, '.');
    return end && (same_text(end, ".ttf") == 0 || same_text(end, ".otf") == 0 || same_text(end, ".ttc") == 0);
}

static uint8_t *read_all(const char *path, size_t *len) {
#ifdef _WIN32
    wchar_t wide[4096];
    FILE *file = MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, 4096) ? _wfopen(wide, L"rb") : NULL;
#else
    FILE *file = fopen(path, "rb");
#endif
    if (!file) return NULL;
    uint8_t *data = NULL;
    const long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    if (size > 0 && fseek(file, 0, SEEK_SET) == 0 && (data = malloc((size_t)size)) && fread(data, 1, (size_t)size, file) != (size_t)size) {
        free(data);
        data = NULL;
    }
    fclose(file);
    *len = data ? (size_t)size : 0;
    return data;
}

// Whether a font calls itself `post`, its one name without spaces.
static bool is_called(const stbtt_fontinfo *info, const char *post) {
    int len = 0;
    const char *name = stbtt_GetFontNameString(info, &len, STBTT_PLATFORM_ID_MICROSOFT, STBTT_MS_EID_UNICODE_BMP, STBTT_MS_LANG_ENGLISH, 6);
    const size_t wanted = strlen(post);
    if (name) {
        if ((size_t)len != wanted * 2) return false;
        for (size_t i = 0; i < wanted; i++) if (name[i * 2] != 0 || name[i * 2 + 1] != post[i]) return false;
        return true;
    }
    name = stbtt_GetFontNameString(info, &len, STBTT_PLATFORM_ID_MAC, STBTT_MAC_EID_ROMAN, STBTT_MAC_LANG_ENGLISH, 6);
    return name && (size_t)len == wanted && memcmp(name, post, wanted) == 0;
}

// Reads a font into `f`. Without `data` afterwards there is none.
static void read_font(Font *f) {
    VizFontFile found = {0};
    const bool given = is_file(f->name);
    if (given) found.path = strdup(f->name);
    else if (!viz_font_find(f->name, f->style, &found)) return;
    if (!found.data && found.path) found.data = read_all(found.path, &found.len);
    int offset = -1;
    if (found.data && found.len > 64) {
        if (found.offset) offset = (int)found.offset;
        else if (found.post[0]) {
            const int count = stbtt_GetNumberOfFonts(found.data);
            for (int i = 0; i < count && offset < 0; i++) {
                stbtt_fontinfo info;
                const int at = stbtt_GetFontOffsetForIndex(found.data, i);
                if (at >= 0 && stbtt_InitFont(&info, found.data, at) && (count == 1 || is_called(&info, found.post))) offset = at;
            }
        } else offset = stbtt_GetFontOffsetForIndex(found.data, found.index);
    }
    if (offset >= 0 && (size_t)offset < found.len && stbtt_InitFont(&f->info, found.data, offset)) f->data = found.data;
    else free(found.data);
    free(found.path);
}

static Font *open_font(const char *name, uint32_t style) {
    Font *place = &fonts[0];
    for (int i = 0; i < FONTS; i++) {
        Font *f = &fonts[i];
        if (f->name && f->style == style && strcmp(f->name, name) == 0) {
            f->used = ++uses;
            return f->data ? f : NULL;
        }
        if (f->used < place->used) place = f;
    }
    free(place->name);
    free(place->data);
    *place = (Font){.name = strdup(name), .style = style, .used = ++uses};
    if (!place->name) return NULL;
    read_font(place);
    return place->data ? place : NULL;
}

static Font *asked_font(const uint8_t *name, size_t len, uint32_t style, char *text, size_t cap) {
    if (len >= cap) {
        viz_fail("that font's name is too long");
        return NULL;
    }
    memcpy(text, name, len);
    text[len] = 0;
    Font *f = open_font(text, style);
    if (!f) viz_fail(is_file(text) ? "%s is not a font this app can read" : "there is no font called %s here", text);
    return f;
}

// The next letter of UTF-8, 0xFFFD for what is broken.
static uint32_t next_letter(const uint8_t **at, const uint8_t *end) {
    const uint8_t first = *(*at)++;
    const int more = first < 0x80 ? 0 : first >= 0xF0 ? 3 : first >= 0xE0 ? 2 : first >= 0xC0 ? 1 : -1;
    if (more < 0 || end - *at < more) return 0xFFFD;
    uint32_t code = more == 0 ? first : first & (0x3F >> more);
    for (int i = 0; i < more; i++) code = code << 6 | (*(*at)++ & 0x3F);
    return code;
}

// The font that has a letter, `f` itself if it can, and which of its glyphs that is.
static Font *font_with(Font *f, uint32_t code, int *glyph) {
    if ((*glyph = stbtt_FindGlyphIndex(&f->info, (int)code))) return f;
    for (size_t i = 0; i < sizeof others / sizeof *others; i++) {
        Font *other = open_font(others[i], f->style);
        if (!other) other = open_font(others[i], 0);
        if (other && (*glyph = stbtt_FindGlyphIndex(&other->info, (int)code))) return other;
    }
    return f; // its own sign for a letter it does not have
}

static double width_of(const Font *f, int glyph) {
    int advance = 0, side = 0;
    stbtt_GetGlyphHMetrics(&f->info, glyph, &advance, &side);
    return advance * (double)stbtt_ScaleForMappingEmToPixels(&f->info, 1.0f);
}

uint64_t viz_font_measure(const uint8_t *font, size_t font_len, uint32_t style, const uint8_t *line, size_t line_len, float *out, size_t cap) {
    char name[4096];
    Font *f = asked_font(font, font_len, style, name, sizeof name);
    if (!f) return UINT64_MAX;
    uint64_t count = 0;
    double pen = 0.0;
    const Font *last = NULL;
    int before = 0;
    for (const uint8_t *at = line, *end = line + line_len; at < end && (count + 1) * 2 <= cap; count++) {
        int glyph = 0;
        const Font *with = font_with(f, next_letter(&at, end), &glyph);
        if (with == last) pen += stbtt_GetGlyphKernAdvance(&with->info, before, glyph) * (double)stbtt_ScaleForMappingEmToPixels(&with->info, 1.0f);
        const double width = width_of(with, glyph);
        out[count * 2] = (float)pen;
        out[count * 2 + 1] = (float)width;
        pen += width;
        last = with;
        before = glyph;
    }
    return count;
}

typedef struct { float *out; size_t cap; uint64_t count; double scale, left, x, y; } Outline;

static void add_corner(Outline *o, double x, double y, bool starts) {
    if ((o->count + 1) * 3 <= o->cap) {
        float *to = o->out + o->count * 3;
        to[0] = (float)(x * o->scale - o->left);
        to[1] = (float)(y * o->scale - MIDDLE);
        to[2] = starts ? 1.0f : 0.0f;
    }
    o->count++;
    o->x = x;
    o->y = y;
}

// A curve of the third degree, in as many lines as it takes to look round on a full screen.
static void add_bend(Outline *o, double x1, double y1, double x2, double y2, double x3, double y3) {
    const double x0 = o->x, y0 = o->y;
    const double bent = MAX(hypot(x0 - 2.0 * x1 + x2, y0 - 2.0 * y1 + y2), hypot(x1 - 2.0 * x2 + x3, y1 - 2.0 * y2 + y3)) * o->scale;
    const int lines = MIN(MAX((int)ceil(sqrt(bent * 0.75 / 0.0015)), 1), 24);
    for (int i = 1; i <= lines; i++) {
        const double t = (double)i / lines, u = 1.0 - t;
        add_corner(o, u * u * u * x0 + 3.0 * u * u * t * x1 + 3.0 * u * t * t * x2 + t * t * t * x3,
                   u * u * u * y0 + 3.0 * u * u * t * y1 + 3.0 * u * t * t * y2 + t * t * t * y3, false);
    }
}

uint64_t viz_font_outline(const uint8_t *font, size_t font_len, uint32_t style, const uint8_t *letter, size_t letter_len, float *out, size_t cap) {
    char name[4096];
    Font *f = letter_len ? asked_font(font, font_len, style, name, sizeof name) : NULL;
    if (!f) return 0;
    int glyph = 0;
    const Font *with = font_with(f, next_letter(&letter, letter + letter_len), &glyph);
    stbtt_vertex *parts = NULL;
    const int count = stbtt_GetGlyphShape(&with->info, glyph, &parts);
    Outline o = {.out = out, .cap = cap, .scale = (double)stbtt_ScaleForMappingEmToPixels(&with->info, 1.0f), .left = width_of(with, glyph) * 0.5};
    for (int i = 0; i < count; i++) {
        const stbtt_vertex *p = &parts[i];
        if (p->type == STBTT_vmove) add_corner(&o, p->x, p->y, true);
        else if (p->type == STBTT_vline) add_corner(&o, p->x, p->y, false);
        else if (p->type == STBTT_vcubic) add_bend(&o, p->cx, p->cy, p->cx1, p->cy1, p->x, p->y);
        else if (p->type == STBTT_vcurve) {
            add_bend(&o, o.x + (p->cx - o.x) * 2.0 / 3.0, o.y + (p->cy - o.y) * 2.0 / 3.0, p->x + (p->cx - p->x) * 2.0 / 3.0, p->y + (p->cy - p->y) * 2.0 / 3.0, p->x, p->y);
        }
    }
    stbtt_FreeShape(&with->info, parts);
    return o.count * 3 <= cap ? o.count : 0;
}

uint64_t viz_font_load(const uint8_t *font, size_t font_len, uint32_t style, const uint8_t *letters, size_t letters_len) {
    char name[4096];
    Font *f = asked_font(font, font_len, style, name, sizeof name);
    if (!f) return UINT64_MAX;
    // Which picture it is, for the next time these letters are wanted.
    const size_t room = font_len + letters_len + 32;
    char *key = malloc(room);
    if (!key) return UINT64_MAX;
    snprintf(key, room, "font\n%s\n%u\n%.*s", name, style, (int)letters_len, (const char *)letters);
    uint64_t slot = viz_image_put(key, NULL, 0, 0);
    if (slot != UINT64_MAX) {
        free(key);
        return slot;
    }
    uint32_t codes[MOST_LETTERS], count = 0;
    for (const uint8_t *at = letters, *end = letters + letters_len; at < end;) {
        if (count == MOST_LETTERS) {
            viz_fail("a text can have %d different letters", MOST_LETTERS);
            free(key);
            return UINT64_MAX;
        }
        codes[count++] = next_letter(&at, end);
    }
    const uint32_t columns = MAX((uint32_t)ceil(sqrt(count)), 1), rows = MAX((count + columns - 1) / columns, 1);
    const uint32_t cell = MIN((uint32_t)LARGEST_CELL, LARGEST_PICTURE / columns);
    const uint32_t width = columns * cell, height = rows * cell;
    const double size = cell / CELL;
    uint8_t *pixels = calloc((size_t)width * height, 4), *drawn = malloc((size_t)cell * cell);
    for (uint32_t i = 0; pixels && drawn && i < count; i++) {
        int glyph = 0, x0, y0, x1, y1;
        const Font *with = font_with(f, codes[i], &glyph);
        const float scale = stbtt_ScaleForMappingEmToPixels(&with->info, (float)size);
        stbtt_GetGlyphBitmapBox(&with->info, glyph, scale, scale, &x0, &y0, &x1, &y1);
        const int left = (int)lround((cell - width_of(with, glyph) * size) * 0.5) + x0, top = (int)lround(cell * 0.5 + MIDDLE * size) + y0;
        const int w = MIN(x1 - x0, (int)cell), h = MIN(y1 - y0, (int)cell);
        if (w <= 0 || h <= 0) continue;
        memset(drawn, 0, (size_t)cell * cell);
        stbtt_MakeGlyphBitmap(&with->info, drawn, w, h, (int)cell, scale, scale, glyph);
        uint8_t *corner = pixels + ((size_t)(i / columns) * cell * width + (i % columns) * cell) * 4;
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                const int to_x = left + x, to_y = top + y;
                // Nothing on the very edge, which belongs to the neighbour as much.
                if (to_x < 1 || to_x >= (int)cell - 1 || to_y < 1 || to_y >= (int)cell - 1) continue;
                memset(corner + ((size_t)to_y * width + (size_t)to_x) * 4, drawn[(size_t)y * cell + (size_t)x], 4);
            }
        }
    }
    if (pixels && drawn) slot = viz_image_put(key, pixels, width, height);
    else viz_fail("out of memory");
    free(drawn);
    free(pixels);
    free(key);
    return slot;
}
