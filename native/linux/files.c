// Paths, and still images through FFmpeg. The twin of ../win/files.c.
#include "linux.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include <fontconfig/fontconfig.h>
#include <immintrin.h>
#include <libavcodec/avcodec.h>
#include <libavutil/display.h>
#include <libavutil/log.h>
#include <libavutil/opt.h>
#include <math.h>
#include <stdio.h>
#include <strings.h>
#include <unistd.h>

#include "frames.h"

// --- Text ---------------------------------------------------------------------------------

char *text_of(const uint8_t *text, size_t len) {
    char *made = malloc(len + 1);
    if (!made) return NULL;
    memcpy(made, text, len);
    made[len] = 0;
    return made;
}

size_t give_text(const char *text, uint8_t *out, size_t cap) {
    const size_t len = text ? strlen(text) : 0;
    if (len) memcpy(out, text, MIN(len, cap));
    return len;
}

char *whole_path(const uint8_t *path, size_t len) {
    char *given = memchr(path, 0, len) ? NULL : text_of(path, len), *made = NULL;
    const char *home = getenv("HOME");
    char here[4096];
    if (given && given[0] == '/') return given;
    if (given && given[0] == '~' && (given[1] == 0 || given[1] == '/') && home) {
        if (asprintf(&made, "%s%s", home, given + 1) < 0) made = NULL;
    } else if (given && getcwd(here, sizeof here)) {
        if (asprintf(&made, "%s/%s", here, given) < 0) made = NULL;
    }
    free(given);
    if (!made) viz_fail("the path %.*s cannot be read", (int)MIN(len, 512), (const char *)path);
    return made;
}

const char *file_name(const char *path) {
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static bool ends_with(const char *name, const char *end) {
    const char *dot = strrchr(name, '.');
    return dot && strcasecmp(dot, end) == 0;
}

bool is_image_name(const char *name) {
    static const char *const ends[] = {".png", ".jpg", ".jpeg", ".jfif", ".gif", ".bmp", ".tif", ".tiff", ".webp", ".avif", ".ico", ".dds", ".tga", ".qoi"};
    for (size_t i = 0; i < COUNT(ends); i++) if (ends_with(name, ends[i])) return true;
    return false;
}

// --- Frames -------------------------------------------------------------------------------

AVFrame *to_bgra(SwsContext **with, AVFrame *from, int width, int height) {
    if (!*with) {
        if (!(*with = sws_alloc_context())) return NULL;
        (*with)->flags = SWS_BILINEAR | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INT;
        (*with)->threads = 0; // as many as there are
    }
    // Many files do not say how their colours are meant. By custom the larger pictures are BT.709.
    const AVPixFmtDescriptor *kind = av_pix_fmt_desc_get(from->format);
    if (kind && !(kind->flags & AV_PIX_FMT_FLAG_RGB) && from->colorspace == AVCOL_SPC_UNSPECIFIED) from->colorspace = from->height >= 720 ? AVCOL_SPC_BT709 : AVCOL_SPC_SMPTE170M;
    AVFrame *to = av_frame_alloc();
    if (!to) return NULL;
    to->format = AV_PIX_FMT_BGRA;
    to->width = width;
    to->height = height;
    to->colorspace = AVCOL_SPC_RGB;
    to->color_range = AVCOL_RANGE_JPEG;
    // Only what is brighter than a screen has to be brought into its range; the rest stays as it was made.
    const bool bright = from->color_trc == AVCOL_TRC_SMPTE2084 || from->color_trc == AVCOL_TRC_ARIB_STD_B67;
    to->color_primaries = bright ? AVCOL_PRI_BT709 : from->color_primaries;
    to->color_trc = bright ? AVCOL_TRC_BT709 : from->color_trc;
    if (sws_scale_frame(*with, to, from) < 0) av_frame_free(&to);
    return to;
}

bool has_alpha(const AVFrame *f) {
    const AVPixFmtDescriptor *kind = av_pix_fmt_desc_get(f->format);
    return kind && kind->flags & (AV_PIX_FMT_FLAG_ALPHA | AV_PIX_FMT_FLAG_PAL);
}

int quarters_of(const int32_t *matrix) {
    const double turn = matrix ? av_display_rotation_get(matrix) : 0.0; // against the clock
    return isnan(turn) ? 0 : ((int)lround(-turn / 90.0) % 4 + 4) % 4;
}

// --- Images -------------------------------------------------------------------------------

// Premultiplied linear light, so filtering never drags a dark fringe around the edge. All processors that run
// Blood have F16C.
static float light[256];
__attribute__((constructor)) static void before_all(void) {
    av_log_set_level(AV_LOG_FATAL); // what is wrong with a file is told in the window
    for (int i = 0; i < 256; i++) light[i] = i <= 10 ? i / 255.0f / 12.92f : powf((i / 255.0f + 0.055f) / 1.055f, 2.4f);
}

__attribute__((target("f16c"))) void to_linear(const uint8_t *from, uint16_t *to, size_t count) {
    for (size_t i = 0; i < count; i++, from += 4, to += 4) {
        const float alpha = from[3] / 255.0f;
        const __m128 texel = _mm_set_ps(alpha, light[from[0]] * alpha, light[from[1]] * alpha, light[from[2]] * alpha);
        _mm_storel_epi64((__m128i *)to, _mm_cvtps_ph(texel, _MM_FROUND_TO_NEAREST_INT));
    }
}

// The first picture of a file, or NULL.
static AVFrame *decode_first(const char *file) {
    AVFormatContext *in = NULL;
    AVCodecContext *decoder = NULL;
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    AVDictionary *wishes = NULL;
    bool ok = false;
    av_dict_set(&wishes, "pattern_type", "none", 0); // a % in the name is only a %
    if (packet && frame && avformat_open_input(&in, file, NULL, &wishes) == 0) {
        const AVCodec *codec = NULL;
        // What it takes to find them is only read when the file does not say.
        int stream = av_find_best_stream(in, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
        if (stream < 0 && avformat_find_stream_info(in, NULL) >= 0) stream = av_find_best_stream(in, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
        if (stream >= 0) decoder = avcodec_alloc_context3(codec);
        ok = decoder && avcodec_parameters_to_context(decoder, in->streams[stream]->codecpar) >= 0 && avcodec_open2(decoder, codec, NULL) == 0;
        bool found = false, more = true;
        while (ok && !found && more) {
            more = av_read_frame(in, packet) >= 0;
            if (more && packet->stream_index == stream) avcodec_send_packet(decoder, packet);
            else if (!more) avcodec_send_packet(decoder, NULL);
            av_packet_unref(packet);
            found = avcodec_receive_frame(decoder, frame) == 0;
        }
        ok = ok && found;
    }
    av_dict_free(&wishes);
    av_packet_free(&packet);
    avcodec_free_context(&decoder);
    avformat_close_input(&in);
    if (!ok) av_frame_free(&frame);
    return frame;
}

// The same picture turned and mirrored as the camera noted, tightly packed.
static uint32_t *turn_upright(const AVFrame *f, const int32_t *matrix, uint32_t *width, uint32_t *height) {
    const int w = f->width, h = f->height;
    const int a = matrix ? (matrix[0] > 0) - (matrix[0] < 0) : 1, b = matrix ? (matrix[1] > 0) - (matrix[1] < 0) : 0;
    const int c = matrix ? (matrix[3] > 0) - (matrix[3] < 0) : 0, d = matrix ? (matrix[4] > 0) - (matrix[4] < 0) : 1;
    const bool sound = (a && d && !b && !c) || (b && c && !a && !d);
    *width = (uint32_t)(sound && b ? h : w);
    *height = (uint32_t)(sound && b ? w : h);
    uint32_t *made = malloc((size_t)w * (size_t)h * 4);
    if (!made) return NULL;
    // Where the first pixel goes, and how far apart its neighbours to the right and below end up.
    const ptrdiff_t row = (ptrdiff_t)*width;
    const ptrdiff_t right = sound ? a + b * row : 1, below = sound ? c + d * row : row;
    uint32_t *start = made + (right < 0 ? -right * (w - 1) : 0) + (below < 0 ? -below * (h - 1) : 0);
    for (int y = 0; y < h; y++) {
        const uint8_t *from = f->data[0] + (ptrdiff_t)y * f->linesize[0];
        uint32_t *to = start + y * below;
        for (int x = 0; x < w; x++, to += right) memcpy(to, from + x * 4, 4);
    }
    return made;
}

Picture *read_image(const char *file, uint32_t largest) {
    if (access(file, R_OK) != 0) {
        viz_fail("there is no image at %s", file);
        return NULL;
    }
    AVFrame *frame = decode_first(file), *plain = NULL;
    VkPhysicalDeviceProperties about = {.limits.maxImageDimension2D = 16384};
    if (gpu.card) vkGetPhysicalDeviceProperties(gpu.card, &about);
    const uint32_t most = about.limits.maxImageDimension2D;
    if (!frame) {
        viz_fail("could not read %s", file_name(file));
        return NULL;
    }
    int w = frame->width, h = frame->height;
    if (largest > 0 && MAX(w, h) > (int)largest) {
        const double scale = (double)largest / MAX(w, h);
        w = MAX((int)lround(w * scale), 1);
        h = MAX((int)lround(h * scale), 1);
    }
    Picture *made = NULL;
    if ((uint32_t)w > most || (uint32_t)h > most) viz_fail("the image is too large: %dx%d", w, h);
    else {
        SwsContext *with = sws_alloc_context();
        if (with) with->flags = (w != frame->width ? SWS_AREA : SWS_BICUBIC) | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INT;
        plain = with ? to_bgra(&with, frame, w, h) : NULL;
        const AVFrameSideData *noted = largest > 0 ? av_frame_get_side_data(frame, AV_FRAME_DATA_DISPLAYMATRIX) : NULL;
        uint32_t width = 0, height = 0;
        uint32_t *pixels = plain ? turn_upright(plain, noted ? (const int32_t *)noted->data : NULL, &width, &height) : NULL;
        uint16_t *linear = pixels ? malloc((size_t)width * height * 8) : NULL;
        if (linear) {
            to_linear((const uint8_t *)pixels, linear, (size_t)width * height);
            made = picture_make(VK_FORMAT_R16G16B16A16_SFLOAT, width, height, WITH_MIPS, linear, (size_t)width * 8);
        }
        if (!plain) viz_fail("could not read %s", file_name(file));
        else if (!made) viz_fail("not enough memory for the image: %dx%d", w, h);
        free(linear);
        free(pixels);
        sws_free_context(&with);
    }
    av_frame_free(&plain);
    av_frame_free(&frame);
    return made;
}

bool write_picture(const uint8_t *bgra, uint32_t stride, uint32_t w, uint32_t h, const char *file, uint32_t width) {
    const bool jpeg = ends_with(file, ".jpg"), smaller = width > 0 && width < w;
    AVFrame *from = av_frame_alloc(), *to = av_frame_alloc();
    SwsContext *with = sws_alloc_context();
    const AVCodec *codec = avcodec_find_encoder(jpeg ? AV_CODEC_ID_MJPEG : AV_CODEC_ID_PNG);
    AVCodecContext *encoder = codec ? avcodec_alloc_context3(codec) : NULL;
    AVPacket *packet = av_packet_alloc();
    bool ok = from && to && with && encoder && packet;
    if (ok) {
        *from = (AVFrame){.data = {(uint8_t *)bgra}, .linesize = {(int)stride}, .extended_data = from->data, .format = AV_PIX_FMT_BGR0, .width = (int)w, .height = (int)h, .colorspace = AVCOL_SPC_RGB, .color_range = AVCOL_RANGE_JPEG, .color_primaries = AVCOL_PRI_UNSPECIFIED, .color_trc = AVCOL_TRC_UNSPECIFIED};
        to->format = encoder->pix_fmt = jpeg ? AV_PIX_FMT_YUV444P : AV_PIX_FMT_RGB24;
        to->width = encoder->width = (int)(smaller ? width : w);
        to->height = encoder->height = (int)(smaller ? (uint64_t)h * width / w : h);
        to->color_range = encoder->color_range = AVCOL_RANGE_JPEG;
        to->colorspace = encoder->colorspace = jpeg ? AVCOL_SPC_SMPTE170M : AVCOL_SPC_RGB;
        encoder->time_base = (AVRational){1, 1};
        encoder->flags |= AV_CODEC_FLAG_QSCALE;
        encoder->global_quality = 3 * FF_QP2LAMBDA;
        encoder->compression_level = 3;
        to->quality = encoder->global_quality;
        with->flags = SWS_AREA | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INT;
        ok = sws_scale_frame(with, to, from) >= 0 && avcodec_open2(encoder, codec, NULL) == 0
          && avcodec_send_frame(encoder, to) == 0 && avcodec_receive_packet(encoder, packet) == 0;
    }
    FILE *out = ok ? fopen(file, "wb") : NULL;
    ok = out && fwrite(packet->data, 1, (size_t)packet->size, out) == (size_t)packet->size;
    if (out) ok = fclose(out) == 0 && ok;
    av_packet_free(&packet);
    avcodec_free_context(&encoder);
    sws_free_context(&with);
    av_frame_free(&to);
    av_free(from); // its pixels are the caller's
    return ok;
}

// --- Fonts --------------------------------------------------------------------------------

bool viz_font_find(const char *family, uint32_t style, VizFontFile *found) {
    FcPattern *asked = FcPatternCreate();
    if (!asked) return false;
    FcPatternAddString(asked, FC_FAMILY, (const FcChar8 *)family);
    FcPatternAddInteger(asked, FC_WEIGHT, style & 1 ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
    FcPatternAddInteger(asked, FC_SLANT, style & 2 ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
    FcConfigSubstitute(NULL, asked, FcMatchPattern);
    FcDefaultSubstitute(asked);
    FcResult result;
    FcPattern *match = FcFontMatch(NULL, asked, &result);
    FcPatternDestroy(asked);
    if (!match) return false;
    // It always finds something, so see whether that is the one.
    bool same = false;
    FcChar8 *name = NULL, *file = NULL;
    for (int i = 0; !same && FcPatternGetString(match, FC_FAMILY, i, &name) == FcResultMatch; i++) same = strcasecmp((const char *)name, family) == 0;
    if (same && FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch) {
        int index = 0;
        FcPatternGetInteger(match, FC_INDEX, 0, &index);
        found->path = strdup((const char *)file);
        found->index = index & 0xFFFF; // above that is a variation of it
    }
    FcPatternDestroy(match);
    return found->path;
}

uint64_t viz_font_names(uint8_t *out, size_t cap) {
    FcPattern *any = FcPatternBuild(NULL, FC_SCALABLE, FcTypeBool, FcTrue, (char *)NULL);
    FcObjectSet *wanted = FcObjectSetBuild(FC_FAMILY, (char *)NULL);
    FcFontSet *all = any && wanted ? FcFontList(NULL, any, wanted) : NULL;
    size_t len = 0;
    for (int i = 0; all && i < all->nfont; i++) {
        FcChar8 *name = NULL;
        if (FcPatternGetString(all->fonts[i], FC_FAMILY, 0, &name) != FcResultMatch) continue;
        const size_t more = strlen((const char *)name);
        if (len + more + 1 > cap) break;
        memcpy(out + len, name, more);
        out[len + more] = '\n';
        len += more + 1;
    }
    if (all) FcFontSetDestroy(all);
    if (wanted) FcObjectSetDestroy(wanted);
    if (any) FcPatternDestroy(any);
    return len;
}

// --- Letters ------------------------------------------------------------------------------

// Printable ASCII from `!` in one row of cells, white on black. A cell is two letters wide with the letter in its
// middle, so wide ones never show up beside their neighbours. It is the font of ../win/engine.c, in its places.
uint8_t *draw_letters(uint32_t *made_width, uint32_t *made_height) {
    enum { FIRST = 33, LETTERS = 94, SIZE = 128 };
    static const uint8_t font_file[] = {
#embed "../win/DejaVuSansMono-Bold.ttf"
    };
    const uint32_t width = (uint32_t)ceil(2.0 * SIZE * 0.602 * LETTERS); // stage.GLYPH_ADVANCE
    uint8_t *pixels = calloc(width, SIZE);
    FT_Library library = NULL;
    FT_Face face = NULL;
    const int baseline = SIZE - (int)lround(SIZE * 0.24);
    bool ok = pixels && FT_Init_FreeType(&library) == 0 && FT_New_Memory_Face(library, font_file, sizeof font_file, 0, &face) == 0
           && FT_Set_Pixel_Sizes(face, 0, (FT_UInt)lround(SIZE * 0.98)) == 0;
    for (int i = 0; ok && i < LETTERS; i++) {
        ok = FT_Load_Char(face, (FT_ULong)(FIRST + i), FT_LOAD_RENDER | FT_LOAD_NO_HINTING) == 0;
        const FT_GlyphSlot glyph = face->glyph;
        const int left = (int)lround((i + 0.25) * width / LETTERS) + glyph->bitmap_left, top = baseline - glyph->bitmap_top;
        for (int y = 0; ok && y < (int)glyph->bitmap.rows; y++) {
            for (int x = 0; x < (int)glyph->bitmap.width; x++) {
                const int to_x = left + x, to_y = top + y;
                if (to_x >= 0 && to_x < (int)width && to_y >= 0 && to_y < SIZE) pixels[(uint32_t)to_y * width + (uint32_t)to_x] = glyph->bitmap.buffer[y * glyph->bitmap.pitch + x];
            }
        }
    }
    if (face) FT_Done_Face(face);
    if (library) FT_Done_FreeType(library);
    if (!ok) {
        free(pixels);
        return NULL;
    }
    *made_width = width;
    *made_height = SIZE;
    return pixels;
}
