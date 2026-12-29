#include "model.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#include "model/ufbx.h"
#define CGLTF_IMPLEMENTATION
#include "model/cgltf.h"
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#include "model/stb_image.h"
#pragma clang diagnostic pop

enum { MOST_PARTS = 512, MOST_TEXTURES = 128, MOST_CLIPS = 64, LARGEST_TEXTURE = 2048, MOST_SECONDS = 600 };
static const size_t MOST_MOVEMENT = 256u << 20; // bytes of bones a movement may take

// A matrix as three rows of four; the last one is always 0 0 0 1.
typedef struct { float m[12]; } Place;
static const Place STILL = {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}};

static Place then(const Place *a, const Place *b) { // first b, then a
    Place out;
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 4; c++)
            out.m[r * 4 + c] = a->m[r * 4] * b->m[c] + a->m[r * 4 + 1] * b->m[4 + c] + a->m[r * 4 + 2] * b->m[8 + c] + (c == 3 ? a->m[r * 4 + 3] : 0);
    return out;
}
static void put_at(const Place *p, const float *in, float *out) {
    for (int r = 0; r < 3; r++) out[r] = p->m[r * 4] * in[0] + p->m[r * 4 + 1] * in[1] + p->m[r * 4 + 2] * in[2] + p->m[r * 4 + 3];
}
// Normals keep standing on their faces even when something is stretched.
static void turn_normal(const Place *p, const float *in, float *out) {
    const float *m = p->m;
    const float c[9] = {
        m[5] * m[10] - m[6] * m[9], m[6] * m[8] - m[4] * m[10], m[4] * m[9] - m[5] * m[8],
        m[2] * m[9] - m[1] * m[10], m[0] * m[10] - m[2] * m[8], m[1] * m[8] - m[0] * m[9],
        m[1] * m[6] - m[2] * m[5], m[2] * m[4] - m[0] * m[6], m[0] * m[5] - m[1] * m[4]};
    const float flip = m[0] * c[0] + m[1] * c[1] + m[2] * c[2] < 0 ? -1.0f : 1.0f;
    float v[3], long_ = 0;
    for (int r = 0; r < 3; r++) v[r] = flip * (c[r * 3] * in[0] + c[r * 3 + 1] * in[1] + c[r * 3 + 2] * in[2]), long_ += v[r] * v[r];
    long_ = sqrtf(long_);
    for (int r = 0; r < 3; r++) out[r] = long_ > 0 ? v[r] / long_ : 0;
}

// --- Gathering ----------------------------------------------------------------------------

// A corner before it is known which bones move at all.
typedef struct { VizCorner c; uint32_t bones[4]; float weights[4]; } Loose;

typedef struct {
    Model *model;
    Loose *loose;
    size_t count, room, most;
    uint32_t bone_count; // of the file, all of them
    float *rest;
    char folder[1024];
    const void *known[MOST_TEXTURES]; // what each texture was made from
    int known_kind[MOST_TEXTURES];
    bool failed, too_many;
} Maker;

static void add_note(Model *m, const char *fmt, ...) {
    const size_t used = strlen(m->notes);
    char line[200];
    va_list args;
    va_start(args, fmt);
    vsnprintf(line, sizeof line, fmt, args);
    va_end(args);
    if (strstr(m->notes, line) || used + strlen(line) + 2 > sizeof m->notes) return;
    snprintf(m->notes + used, sizeof m->notes - used, "%s\n", line);
}

static Loose *add_loose(Maker *k) {
    if (k->count >= k->most) k->too_many = true;
    if (k->failed || k->too_many) return NULL;
    if (k->count == k->room) {
        const size_t room = k->room ? k->room * 2 : 4096;
        Loose *more = realloc(k->loose, room * sizeof *more);
        if (!more) {
            k->failed = true;
            return NULL;
        }
        k->loose = more;
        k->room = room;
    }
    Loose *made = &k->loose[k->count++];
    *made = (Loose){.c.edges = 7};
    return made;
}

static ModelPart *add_part(Maker *k) {
    Model *m = k->model;
    if (m->part_count == MOST_PARTS) {
        add_note(m, "It has more than %d parts; the rest is left out", MOST_PARTS);
        return NULL;
    }
    if (!m->parts) m->parts = calloc(MOST_PARTS, sizeof *m->parts);
    if (!m->parts) {
        k->failed = true;
        return NULL;
    }
    ModelPart *p = &m->parts[m->part_count++];
    *p = (ModelPart){.first = (uint32_t)k->count, .color = {1, 1, 1, 1}, .rough = 0.6f, .textures = {-1, -1, -1, -1}};
    return p;
}

// A flat normal for triangles that came without.
static void mind_normals(Loose *three) {
    float a[3], b[3];
    for (int i = 0; i < 3; i++) a[i] = three[1].c.at[i] - three[0].c.at[i], b[i] = three[2].c.at[i] - three[0].c.at[i];
    float n[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    const float size = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    for (int k = 0; k < 3; k++) {
        float *to = three[k].c.normal;
        if (to[0] != 0 || to[1] != 0 || to[2] != 0) continue;
        for (int i = 0; i < 3; i++) to[i] = size > 0 ? n[i] / size : i == 1;
    }
}

// --- Files and textures -------------------------------------------------------------------

static FILE *open_file(const char *path) {
#ifdef _WIN32
    wchar_t wide[2048];
    return MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, 2048) ? _wfopen(wide, L"rb") : NULL;
#else
    return fopen(path, "rb");
#endif
}

static void *read_whole(const char *path, size_t *len) {
    FILE *from = open_file(path);
    if (!from) return NULL;
    void *data = NULL;
    fseek(from, 0, SEEK_END);
    const long size = ftell(from);
    rewind(from);
    if (size > 0 && (data = malloc((size_t)size))) {
        *len = fread(data, 1, (size_t)size, from);
        if (*len != (size_t)size) {
            free(data);
            data = NULL;
        }
    }
    fclose(from);
    return data;
}

static const char *last_part(const char *path) {
    const char *name = path;
    for (const char *c = path; *c; c++) if (*c == '/' || *c == '\\') name = c + 1;
    return name;
}

// A picture beside the model. The path in the file is often one of another computer, so its name alone is tried as well.
static void *find_picture(Maker *k, const char *path, size_t *len) {
    char tried[2400], name[512];
    snprintf(name, sizeof name, "%s", last_part(path));
    const char *const places[] = {"%s%s", "%stextures/%s", "%sTextures/%s", "%stexture/%s", "%s../textures/%s", "%s../Textures/%s"};
    snprintf(tried, sizeof tried, "%s%s", k->folder, path);
    for (char *c = tried; *c; c++) if (*c == '\\') *c = '/';
    void *data = read_whole(tried, len);
    for (size_t i = 0; !data && i < sizeof places / sizeof *places; i++) {
        #pragma clang diagnostic ignored "-Wformat-nonliteral"
        snprintf(tried, sizeof tried, places[i], k->folder, name);
        data = read_whole(tried, len);
    }
    return data;
}

// Half as large, for pictures finer than anyone sees on a stage.
static void halve(ModelTexture *t) {
    const uint32_t w = t->width / 2 > 0 ? t->width / 2 : 1, h = t->height / 2 > 0 ? t->height / 2 : 1;
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            const uint32_t x1 = x * 2 + 1 < t->width ? x * 2 + 1 : x * 2, y1 = y * 2 + 1 < t->height ? y * 2 + 1 : y * 2;
            for (int c = 0; c < 4; c++) {
                const uint32_t sum = t->pixels[((size_t)y * 2 * t->width + x * 2) * 4 + (size_t)c] + t->pixels[((size_t)y * 2 * t->width + x1) * 4 + (size_t)c]
                                   + t->pixels[((size_t)y1 * t->width + x * 2) * 4 + (size_t)c] + t->pixels[((size_t)y1 * t->width + x1) * 4 + (size_t)c];
                t->pixels[((size_t)y * w + x) * 4 + (size_t)c] = (uint8_t)((sum + 2) / 4);
            }
        }
    }
    t->width = w;
    t->height = h;
}

static bool decode(const void *data, size_t len, ModelTexture *t) {
    int w = 0, h = 0, channels = 0;
    if (!data || len == 0 || len > INT32_MAX) return false;
    t->pixels = stbi_load_from_memory(data, (int)len, &w, &h, &channels, 4);
    if (!t->pixels) return false;
    t->width = (uint32_t)w;
    t->height = (uint32_t)h;
    while (t->width > LARGEST_TEXTURE || t->height > LARGEST_TEXTURE) halve(t);
    return true;
}

static int known_texture(const Maker *k, const void *source, int kind) {
    for (uint32_t i = 0; i < k->model->texture_count; i++) if (k->known[i] == source && k->known_kind[i] == kind) return (int)i;
    return -1;
}

// Keeps a texture, or its place when there are too many.
static int keep_texture(Maker *k, ModelTexture t, const void *source, int kind) {
    Model *m = k->model;
    if (!m->textures) m->textures = calloc(MOST_TEXTURES, sizeof *m->textures);
    if (!m->textures || m->texture_count == MOST_TEXTURES) {
        stbi_image_free(t.pixels);
        return -1;
    }
    t.is_color = kind == OF_COLOR || kind == OF_GLOW;
    k->known[m->texture_count] = source;
    k->known_kind[m->texture_count] = kind;
    m->textures[m->texture_count] = t;
    return (int)m->texture_count++;
}

// A texture from what the file holds, or else from a file of its own.
static int add_texture(Maker *k, const void *source, int kind, const void *data, size_t len, const char *path) {
    const int known = known_texture(k, source, kind);
    if (known >= 0) return known;
    ModelTexture t = {0};
    void *own = NULL;
    if (!data || len == 0) data = own = find_picture(k, path, &len);
    const bool ok = decode(data, len, &t);
    if (!data) add_note(k->model, "Missing picture: %s", last_part(path));
    else if (!ok) add_note(k->model, "Unreadable picture: %s", *path ? last_part(path) : "one in the file");
    free(own);
    return ok ? keep_texture(k, t, source, kind) : -1;
}

// --- FBX ----------------------------------------------------------------------------------

static Place place_of(const ufbx_matrix *m) {
    return (Place){{(float)m->m00, (float)m->m01, (float)m->m02, (float)m->m03, (float)m->m10, (float)m->m11, (float)m->m12, (float)m->m13, (float)m->m20, (float)m->m21, (float)m->m22, (float)m->m23}};
}

static const ufbx_texture *file_of(const ufbx_material_map *map) {
    const ufbx_texture *t = map->texture;
    if (!t || !map->texture_enabled) return NULL;
    return t->file_textures.count > 0 ? t->file_textures.data[0] : t;
}

static int fbx_texture(Maker *k, const ufbx_material_map *map, int kind) {
    const ufbx_texture *t = file_of(map);
    if (!t) return -1;
    const char *path = t->relative_filename.length ? t->relative_filename.data : t->filename.data;
    return add_texture(k, t, kind, t->content.data, t->content.size, path);
}

// Roughness and metal are two pictures here and one everywhere else.
static int fbx_surface(Maker *k, const ufbx_material *mat, ModelPart *p) {
    const ufbx_texture *files[2] = {file_of(&mat->pbr.roughness), file_of(&mat->pbr.metalness)};
    if (!files[0] && !files[1]) return -1;
    const int known = known_texture(k, mat, OF_SURFACE);
    if (known >= 0) return known;
    ModelTexture both[2] = {0};
    for (int i = 0; i < 2; i++) {
        if (!files[i]) continue;
        size_t len = files[i]->content.size;
        const char *path = files[i]->relative_filename.length ? files[i]->relative_filename.data : files[i]->filename.data;
        void *own = len ? NULL : find_picture(k, path, &len);
        if (!decode(len && !own ? files[i]->content.data : own, len, &both[i])) add_note(k->model, "Missing picture: %s", last_part(path));
        free(own);
    }
    const ModelTexture *large = both[0].pixels && (!both[1].pixels || both[0].width >= both[1].width) ? &both[0] : &both[1];
    ModelTexture made = {.width = large->width, .height = large->height};
    if (large->pixels) made.pixels = malloc((size_t)made.width * made.height * 4);
    if (made.pixels) {
        for (uint32_t y = 0; y < made.height; y++) {
            for (uint32_t x = 0; x < made.width; x++) {
                uint8_t *to = made.pixels + ((size_t)y * made.width + x) * 4;
                to[0] = to[1] = to[2] = to[3] = 255;
                for (int i = 0; i < 2; i++) {
                    if (!both[i].pixels) continue;
                    const uint32_t sx = (uint32_t)((uint64_t)x * both[i].width / made.width), sy = (uint32_t)((uint64_t)y * both[i].height / made.height);
                    to[1 + i] = both[i].pixels[((size_t)sy * both[i].width + sx) * 4];
                }
            }
        }
        // What has a picture is all in it.
        if (both[0].pixels) p->rough = 1;
        if (both[1].pixels) p->metal = 1;
    }
    for (int i = 0; i < 2; i++) stbi_image_free(both[i].pixels);
    return made.pixels ? keep_texture(k, made, mat, OF_SURFACE) : -1;
}

static void fbx_material(Maker *k, const ufbx_material *mat, ModelPart *p) {
    if (!mat) return;
    const ufbx_material_pbr_maps *pbr = &mat->pbr;
    const float much = pbr->base_factor.has_value ? (float)pbr->base_factor.value_real : 1;
    p->textures[OF_COLOR] = fbx_texture(k, &pbr->base_color, OF_COLOR);
    if (pbr->base_color.has_value) {
        const ufbx_vec3 c = pbr->base_color.value_vec3;
        // Exporters leave black under a picture that is the whole colour.
        const bool under = p->textures[OF_COLOR] >= 0 && c.x + c.y + c.z < 0.001;
        for (int i = 0; i < 3; i++) p->color[i] = under ? 1 : (float)c.v[i] * much;
    }
    if (pbr->roughness.has_value) p->rough = (float)pbr->roughness.value_real;
    if (pbr->metalness.has_value) p->metal = (float)pbr->metalness.value_real;
    if (pbr->emission_color.has_value) {
        const float glow = pbr->emission_factor.has_value ? (float)pbr->emission_factor.value_real : 1;
        for (int i = 0; i < 3; i++) p->glow[i] = (float)pbr->emission_color.value_vec3.v[i] * glow;
    }
    p->textures[OF_GLOW] = fbx_texture(k, &pbr->emission_color, OF_GLOW);
    p->textures[OF_NORMAL] = fbx_texture(k, &pbr->normal_map, OF_NORMAL);
    p->textures[OF_SURFACE] = fbx_surface(k, mat, p);
    if (pbr->opacity.has_value) p->color[3] = (float)pbr->opacity.value_real;
    // Hair and leaves are cut out of their picture.
    if (file_of(&pbr->opacity)) p->cutoff = 0.5f;
    p->clear = p->color[3] < 0.99f;
}

static bool read_fbx(Maker *k, const void *data, size_t len, const char *name) {
    const ufbx_load_opts opts = {
        .target_axes = ufbx_axes_right_handed_y_up, .target_unit_meters = 1, .space_conversion = UFBX_SPACE_CONVERSION_ADJUST_TRANSFORMS,
        .generate_missing_normals = true, .ignore_missing_external_files = true, .clean_skin_weights = true,
    };
    ufbx_error error;
    ufbx_scene *scene = ufbx_load_memory(data, len, &opts, &error);
    if (!scene) {
        viz_fail("%s could not be read: %.*s", name, (int)error.description.length, error.description.data);
        return false;
    }
    // A bone for every node with a mesh, then one for every bone of a skin.
    const uint32_t nodes = (uint32_t)scene->nodes.count, clusters = (uint32_t)scene->skin_clusters.count;
    k->bone_count = nodes + clusters;
    k->rest = malloc((size_t)k->bone_count * sizeof(Place));
    Place *rest = (Place *)k->rest;
    if (!rest) k->failed = true;
    for (uint32_t i = 0; rest && i < nodes; i++) rest[i] = place_of(&scene->nodes.data[i]->geometry_to_world);
    for (uint32_t i = 0; rest && i < clusters; i++) rest[nodes + i] = place_of(&scene->skin_clusters.data[i]->geometry_to_world);

    for (uint32_t n = 0; n < nodes && !k->failed && !k->too_many; n++) {
        const ufbx_node *node = scene->nodes.data[n];
        const ufbx_mesh *mesh = node->mesh;
        if (!mesh || !node->visible) continue;
        const ufbx_skin_deformer *skin = mesh->skin_deformers.count > 0 ? mesh->skin_deformers.data[0] : NULL;
        if (mesh->blend_deformers.count > 0) add_note(k->model, "Its shape keys do not move");
        uint32_t *triangles = malloc((mesh->max_face_triangles * 3 + 3) * sizeof *triangles);
        if (!triangles) k->failed = true;
        for (size_t q = 0; triangles && q < mesh->material_parts.count; q++) {
            const ufbx_mesh_part *part = &mesh->material_parts.data[q];
            if (part->num_triangles == 0) continue;
            ModelPart *made = add_part(k);
            if (!made) break;
            const ufbx_material_list *materials = node->materials.count > 0 ? &node->materials : &mesh->materials;
            fbx_material(k, part->index < materials->count ? materials->data[part->index] : NULL, made);
            for (size_t f = 0; f < part->num_faces; f++) {
                const uint32_t count = ufbx_triangulate_face(triangles, mesh->max_face_triangles * 3 + 3, mesh, mesh->faces.data[part->face_indices.data[f]]) * 3;
                for (uint32_t i = 0; i < count; i++) {
                    Loose *l = add_loose(k);
                    if (!l) break;
                    const uint32_t at = triangles[i], vertex = mesh->vertex_indices.data[at];
                    const ufbx_vec3 p = ufbx_get_vertex_vec3(&mesh->vertex_position, at);
                    const ufbx_vec3 normal = mesh->vertex_normal.exists ? ufbx_get_vertex_vec3(&mesh->vertex_normal, at) : (ufbx_vec3){0};
                    for (int c = 0; c < 3; c++) l->c.at[c] = (float)p.v[c], l->c.normal[c] = (float)normal.v[c];
                    if (mesh->vertex_uv.exists) {
                        const ufbx_vec2 uv = ufbx_get_vertex_vec2(&mesh->vertex_uv, at);
                        l->c.uv[0] = (float)uv.x;
                        l->c.uv[1] = 1 - (float)uv.y;
                    }
                    l->bones[0] = n;
                    l->weights[0] = 1;
                    if (skin && vertex < skin->vertices.count && skin->vertices.data[vertex].num_weights > 0) {
                        const ufbx_skin_vertex by = skin->vertices.data[vertex];
                        for (uint32_t w = 0; w < 4; w++) {
                            const bool there = w < by.num_weights;
                            const ufbx_skin_weight one = there ? skin->weights.data[by.weight_begin + w] : (ufbx_skin_weight){0};
                            l->bones[w] = there ? nodes + skin->clusters.data[one.cluster_index]->typed_id : 0;
                            l->weights[w] = there ? (float)one.weight : 0;
                        }
                    }
                    if (i % 3 == 2) mind_normals(l - 2);
                }
            }
            made->count = (uint32_t)k->count - made->first;
        }
        free(triangles);
    }

    Model *m = k->model;
    m->clips = calloc(MOST_CLIPS, sizeof *m->clips);
    for (size_t a = 0; m->clips && !k->failed && a < scene->anim_stacks.count && m->clip_count < MOST_CLIPS; a++) {
        const ufbx_anim_stack *stack = scene->anim_stacks.data[a];
        const double seconds = fmin(stack->time_end - stack->time_begin, MOST_SECONDS);
        if (!(seconds > 0.01)) continue;
        ModelClip *clip = &m->clips[m->clip_count];
        clip->frames = (uint32_t)ceil(seconds * FRAMES_A_SECOND) + 1;
        clip->seconds = (float)seconds;
        const size_t each = (size_t)k->bone_count * sizeof(Place);
        if (each * clip->frames > MOST_MOVEMENT) clip->frames = (uint32_t)(MOST_MOVEMENT / each) > 2 ? (uint32_t)(MOST_MOVEMENT / each) : 2;
        // Blender names them after the thing they move.
        const char *plain = strrchr(stack->name.data, '|');
        snprintf(clip->name, sizeof clip->name, "%s", stack->name.length ? (plain ? plain + 1 : stack->name.data) : "Movement");
        clip->bones = malloc(each * clip->frames);
        bool ok = clip->bones != NULL;
        for (uint32_t f = 0; ok && f < clip->frames; f++) {
            ufbx_scene *now = ufbx_evaluate_scene(scene, stack->anim, stack->time_begin + seconds * f / (clip->frames - 1), NULL, NULL);
            if (!(ok = now != NULL)) break;
            Place *to = (Place *)clip->bones + (size_t)f * k->bone_count;
            for (uint32_t i = 0; i < nodes; i++) to[i] = place_of(&now->nodes.data[i]->geometry_to_world);
            for (uint32_t i = 0; i < clusters; i++) to[nodes + i] = place_of(&now->skin_clusters.data[i]->geometry_to_world);
            ufbx_free_scene(now);
        }
        if (ok) m->clip_count++;
        else {
            free(clip->bones);
            clip->bones = NULL;
            add_note(m, "A movement could not be read: %s", clip->name);
        }
    }
    ufbx_free_scene(scene);
    return true;
}

// --- glTF ---------------------------------------------------------------------------------

static cgltf_result read_beside(const cgltf_memory_options *memory, const cgltf_file_options *file, const char *path, cgltf_size *size, void **data) {
    size_t len = 0;
    (void)memory, (void)file;
    *data = read_whole(path, &len);
    *size = len;
    return *data ? cgltf_result_success : cgltf_result_file_not_found;
}
static void free_beside(const cgltf_memory_options *memory, const cgltf_file_options *file, void *data) {
    (void)memory, (void)file;
    free(data);
}

static int gltf_texture(Maker *k, const cgltf_texture_view *view, int kind, const cgltf_options *options) {
    const cgltf_image *image = view->texture ? view->texture->image : NULL;
    if (!image) {
        if (view->texture) add_note(k->model, "A picture is packed in a way Livebeat cannot read; use png or jpg");
        return -1;
    }
    const int known = known_texture(k, image, kind);
    if (known >= 0) return known;
    if (image->buffer_view) return add_texture(k, image, kind, cgltf_buffer_view_data(image->buffer_view), image->buffer_view->size, image->name ? image->name : "");
    if (!image->uri) return -1;
    if (strncmp(image->uri, "data:", 5) == 0) {
        const char *comma = strchr(image->uri, ',');
        void *data = NULL;
        size_t size = comma ? strlen(comma + 1) : 0;
        while (size > 0 && comma[size] == '=') size--;
        size = size * 3 / 4;
        if (!comma || cgltf_load_buffer_base64(options, size, comma + 1, &data) != cgltf_result_success) return -1;
        const int made = add_texture(k, image, kind, data, size, "");
        free(data);
        return made;
    }
    char path[1024];
    snprintf(path, sizeof path, "%s", image->uri);
    cgltf_decode_uri(path);
    return add_texture(k, image, kind, NULL, 0, path);
}

static void gltf_material(Maker *k, const cgltf_material *mat, ModelPart *p, const cgltf_options *options) {
    if (!mat) return;
    p->rough = 1;
    if (mat->has_pbr_metallic_roughness) {
        const cgltf_pbr_metallic_roughness *r = &mat->pbr_metallic_roughness;
        memcpy(p->color, r->base_color_factor, sizeof p->color);
        p->metal = r->metallic_factor;
        p->rough = r->roughness_factor;
        p->textures[OF_COLOR] = gltf_texture(k, &r->base_color_texture, OF_COLOR, options);
        p->textures[OF_SURFACE] = gltf_texture(k, &r->metallic_roughness_texture, OF_SURFACE, options);
    } else if (mat->has_pbr_specular_glossiness) {
        const cgltf_pbr_specular_glossiness *s = &mat->pbr_specular_glossiness;
        memcpy(p->color, s->diffuse_factor, sizeof p->color);
        p->rough = 1 - s->glossiness_factor;
        p->textures[OF_COLOR] = gltf_texture(k, &s->diffuse_texture, OF_COLOR, options);
    }
    p->textures[OF_NORMAL] = gltf_texture(k, &mat->normal_texture, OF_NORMAL, options);
    p->textures[OF_GLOW] = gltf_texture(k, &mat->emissive_texture, OF_GLOW, options);
    const float glow = mat->has_emissive_strength ? mat->emissive_strength.emissive_strength : 1;
    for (int i = 0; i < 3; i++) p->glow[i] = mat->emissive_factor[i] * glow;
    if (mat->alpha_mode == cgltf_alpha_mode_mask) p->cutoff = mat->alpha_cutoff > 0.01f ? mat->alpha_cutoff : 0.01f;
    p->clear = mat->alpha_mode == cgltf_alpha_mode_blend;
    if (!p->clear) p->color[3] = 1;
}

static Place world_of(const cgltf_node *node) {
    float w[16];
    cgltf_node_transform_world(node, w);
    return (Place){{w[0], w[4], w[8], w[12], w[1], w[5], w[9], w[13], w[2], w[6], w[10], w[14]}};
}

// Where all bones are now: those of the nodes, then those of each skin.
static void gltf_places(const cgltf_data *g, Place *to) {
    for (size_t i = 0; i < g->nodes_count; i++) *to++ = world_of(&g->nodes[i]);
    for (size_t s = 0; s < g->skins_count; s++) {
        const cgltf_skin *skin = &g->skins[s];
        for (size_t j = 0; j < skin->joints_count; j++) {
            Place place = world_of(skin->joints[j]);
            float w[16];
            if (skin->inverse_bind_matrices && cgltf_accessor_read_float(skin->inverse_bind_matrices, j, w, 16)) {
                const Place back = {{w[0], w[4], w[8], w[12], w[1], w[5], w[9], w[13], w[2], w[6], w[10], w[14]}};
                place = then(&place, &back);
            }
            *to++ = place;
        }
    }
}

// Sets what a channel moves to where it is at a second.
static void gltf_move(const cgltf_animation_channel *ch, float second) {
    const cgltf_animation_sampler *s = ch->sampler;
    cgltf_node *node = ch->target_node;
    const bool turns = ch->target_path == cgltf_animation_path_type_rotation;
    if (!node || !s || !s->input || !s->output || s->input->count == 0) return;
    float *to = turns ? node->rotation : ch->target_path == cgltf_animation_path_type_translation ? node->translation : ch->target_path == cgltf_animation_path_type_scale ? node->scale : NULL;
    if (!to) return;
    const size_t many = turns ? 4 : 3, count = s->input->count;
    size_t low = 0, high = count - 1;
    float t0 = 0, t1 = 0;
    while (high - low > 1) {
        const size_t mid = (low + high) / 2;
        cgltf_accessor_read_float(s->input, mid, &t0, 1);
        if (t0 <= second) low = mid; else high = mid;
    }
    cgltf_accessor_read_float(s->input, low, &t0, 1);
    cgltf_accessor_read_float(s->input, high, &t1, 1);
    const float gap = t1 - t0;
    float t = gap > 0 ? (second - t0) / gap : 0;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    float a[4] = {0}, b[4] = {0};
    if (s->interpolation == cgltf_interpolation_type_cubic_spline) {
        float leave[4] = {0}, arrive[4] = {0};
        cgltf_accessor_read_float(s->output, low * 3 + 1, a, many);
        cgltf_accessor_read_float(s->output, low * 3 + 2, leave, many);
        cgltf_accessor_read_float(s->output, high * 3, arrive, many);
        cgltf_accessor_read_float(s->output, high * 3 + 1, b, many);
        const float t2 = t * t, t3 = t2 * t;
        for (size_t i = 0; i < many; i++) to[i] = (2 * t3 - 3 * t2 + 1) * a[i] + (t3 - 2 * t2 + t) * gap * leave[i] + (3 * t2 - 2 * t3) * b[i] + (t3 - t2) * gap * arrive[i];
    } else {
        cgltf_accessor_read_float(s->output, low, a, many);
        cgltf_accessor_read_float(s->output, high, b, many);
        if (s->interpolation == cgltf_interpolation_type_step) t = t < 1 ? 0 : 1;
        float alike = 0;
        for (size_t i = 0; i < many; i++) alike += a[i] * b[i];
        // The short way round.
        const float side = turns && alike < 0 ? -1.0f : 1.0f;
        for (size_t i = 0; i < many; i++) to[i] = a[i] + (b[i] * side - a[i]) * t;
    }
    if (turns) {
        const float size = sqrtf(to[0] * to[0] + to[1] * to[1] + to[2] * to[2] + to[3] * to[3]);
        for (int i = 0; i < 4 && size > 0; i++) to[i] /= size;
    }
}

static bool read_gltf(Maker *k, const void *data, size_t len, const char *path, const char *name) {
    const cgltf_options options = {.file = {.read = read_beside, .release = free_beside}};
    cgltf_data *g = NULL;
    if (cgltf_parse(&options, data, len, &g) != cgltf_result_success) {
        viz_fail("%s could not be read; it may be damaged", name);
        return false;
    }
    if (cgltf_load_buffers(&options, g, path) != cgltf_result_success || cgltf_validate(g) != cgltf_result_success) {
        viz_fail("%s is not complete; it needs the .bin file that came with it", name);
        cgltf_free(g);
        return false;
    }
    size_t bones = g->nodes_count;
    for (size_t s = 0; s < g->skins_count; s++) bones += g->skins[s].joints_count;
    k->bone_count = (uint32_t)bones;
    k->rest = malloc(bones * sizeof(Place) + 1);
    if (k->rest) gltf_places(g, (Place *)k->rest); else k->failed = true;
    bool packed = false;
    for (size_t n = 0; n < g->nodes_count && !k->failed && !k->too_many; n++) {
        const cgltf_node *node = &g->nodes[n];
        if (!node->mesh) continue;
        size_t first_joint = g->nodes_count;
        if (node->skin) for (const cgltf_skin *s = g->skins; s < node->skin; s++) first_joint += s->joints_count;
        for (size_t q = 0; q < node->mesh->primitives_count; q++) {
            const cgltf_primitive *prim = &node->mesh->primitives[q];
            const cgltf_accessor *at = NULL, *normal = NULL, *uv = NULL, *joints = NULL, *weights = NULL;
            for (size_t a = 0; a < prim->attributes_count; a++) {
                const cgltf_attribute *one = &prim->attributes[a];
                if (one->index != 0) continue;
                if (one->type == cgltf_attribute_type_position) at = one->data;
                else if (one->type == cgltf_attribute_type_normal) normal = one->data;
                else if (one->type == cgltf_attribute_type_texcoord) uv = one->data;
                else if (one->type == cgltf_attribute_type_joints) joints = one->data;
                else if (one->type == cgltf_attribute_type_weights) weights = one->data;
            }
            if (prim->has_draco_mesh_compression) packed = true;
            if (!at || prim->type < cgltf_primitive_type_triangles || prim->type > cgltf_primitive_type_triangle_fan || prim->has_draco_mesh_compression) continue;
            if (prim->targets_count > 0) add_note(k->model, "Its shape keys do not move");
            ModelPart *made = add_part(k);
            if (!made) break;
            gltf_material(k, prim->material, made, &options);
            const size_t count = prim->indices ? prim->indices->count : at->count;
            const size_t corners = prim->type == cgltf_primitive_type_triangles ? count / 3 * 3 : count >= 3 ? (count - 2) * 3 : 0;
            for (size_t i = 0; i < corners; i++) {
                size_t which = i;
                if (prim->type == cgltf_primitive_type_triangle_strip) which = i / 3 + (i / 3 % 2 && i % 3 ? 3 - i % 3 : i % 3);
                else if (prim->type == cgltf_primitive_type_triangle_fan) which = i % 3 == 0 ? 0 : i / 3 + i % 3;
                if (prim->indices) which = cgltf_accessor_read_index(prim->indices, which);
                Loose *l = add_loose(k);
                if (!l) break;
                cgltf_accessor_read_float(at, which, l->c.at, 3);
                if (normal) cgltf_accessor_read_float(normal, which, l->c.normal, 3);
                if (uv) cgltf_accessor_read_float(uv, which, l->c.uv, 2);
                l->bones[0] = (uint32_t)n;
                l->weights[0] = 1;
                cgltf_uint four[4] = {0};
                float much[4] = {0};
                if (node->skin && joints && weights && cgltf_accessor_read_uint(joints, which, four, 4) && cgltf_accessor_read_float(weights, which, much, 4) && much[0] + much[1] + much[2] + much[3] > 0) {
                    for (int w = 0; w < 4; w++) {
                        const bool there = four[w] < node->skin->joints_count && much[w] > 0;
                        l->bones[w] = there ? (uint32_t)first_joint + four[w] : 0;
                        l->weights[w] = there ? much[w] : 0;
                    }
                }
                if (i % 3 == 2) mind_normals(l - 2);
            }
            made->count = (uint32_t)k->count - made->first;
        }
    }
    if (packed && k->count == 0) {
        viz_fail("%s is packed with Draco; export it without compression", name);
        cgltf_free(g);
        return false;
    }
    if (packed) add_note(k->model, "Some of it is packed with Draco and left out");

    Model *m = k->model;
    m->clips = calloc(MOST_CLIPS, sizeof *m->clips);
    // Whatever a movement leaves alone is where it was at first.
    typedef struct { float t[3], r[4], s[3]; } Was;
    Was *was = malloc((g->nodes_count + 1) * sizeof *was);
    for (size_t i = 0; was && i < g->nodes_count; i++) {
        memcpy(was[i].t, g->nodes[i].translation, sizeof was[i].t);
        memcpy(was[i].r, g->nodes[i].rotation, sizeof was[i].r);
        memcpy(was[i].s, g->nodes[i].scale, sizeof was[i].s);
    }
    for (size_t a = 0; was && m->clips && !k->failed && a < g->animations_count && m->clip_count < MOST_CLIPS; a++) {
        const cgltf_animation *anim = &g->animations[a];
        float end = 0;
        for (size_t c = 0; c < anim->samplers_count; c++) {
            const cgltf_accessor *in = anim->samplers[c].input;
            float last = 0;
            if (in && in->count > 0 && cgltf_accessor_read_float(in, in->count - 1, &last, 1) && last > end) end = last;
        }
        if (!(end > 0.01f)) continue;
        end = fminf(end, MOST_SECONDS);
        ModelClip *clip = &m->clips[m->clip_count];
        clip->seconds = end;
        clip->frames = (uint32_t)ceilf(end * FRAMES_A_SECOND) + 1;
        const size_t each = bones * sizeof(Place);
        if (each * clip->frames > MOST_MOVEMENT) clip->frames = (uint32_t)(MOST_MOVEMENT / each) > 2 ? (uint32_t)(MOST_MOVEMENT / each) : 2;
        snprintf(clip->name, sizeof clip->name, "%s", anim->name && *anim->name ? anim->name : "Movement");
        clip->bones = malloc(each * clip->frames);
        if (!clip->bones) {
            k->failed = true;
            break;
        }
        for (uint32_t f = 0; f < clip->frames; f++) {
            for (size_t c = 0; c < anim->channels_count; c++) gltf_move(&anim->channels[c], end * (float)f / (float)(clip->frames - 1));
            gltf_places(g, (Place *)clip->bones + f * bones);
        }
        for (size_t i = 0; i < g->nodes_count; i++) {
            memcpy(g->nodes[i].translation, was[i].t, sizeof was[i].t);
            memcpy(g->nodes[i].rotation, was[i].r, sizeof was[i].r);
            memcpy(g->nodes[i].scale, was[i].s, sizeof was[i].s);
        }
        m->clip_count++;
    }
    free(was);
    cgltf_free(g);
    return true;
}

// --- Finishing ----------------------------------------------------------------------------

// Puts everything in the middle and makes it as large as the bodies made here. What never moves is put in its place for
// good, so only what moves needs a bone.
static bool finish(Maker *k, const char *name) {
    Model *m = k->model;
    const Place *rest = (const Place *)k->rest;
    const uint32_t bones = k->bone_count;
    float low[3] = {INFINITY, INFINITY, INFINITY}, high[3] = {-INFINITY, -INFINITY, -INFINITY};
    float (*places)[3] = malloc(k->count * sizeof *places + 1);
    bool *needed = calloc(bones + 1, 1);
    int *place = malloc((bones + 1) * sizeof *place);
    m->corners = malloc(k->count * sizeof *m->corners + 1);
    bool ok = places && needed && place && m->corners;
    if (!ok) viz_fail("not enough memory for the model");
    for (size_t i = 0; ok && i < k->count; i++) {
        Loose *l = &k->loose[i];
        float sum = l->weights[0] + l->weights[1] + l->weights[2] + l->weights[3], out[3] = {0};
        if (!(sum > 0)) l->weights[0] = sum = 1;
        for (int w = 0; w < 4; w++) {
            l->weights[w] /= sum;
            if (l->weights[w] <= 0) continue;
            float one[3];
            put_at(&rest[l->bones[w]], l->c.at, one);
            for (int c = 0; c < 3; c++) out[c] += one[c] * l->weights[w];
        }
        for (int c = 0; c < 3; c++) {
            if (!isfinite(out[c])) out[c] = 0;
            places[i][c] = out[c];
            low[c] = fminf(low[c], out[c]);
            high[c] = fmaxf(high[c], out[c]);
        }
    }
    const float across[3] = {high[0] - low[0], high[1] - low[1], high[2] - low[2]};
    const float size = sqrtf(across[0] * across[0] + across[1] * across[1] + across[2] * across[2]) * 0.5f;
    if (ok && (k->count < 3 || !(size > 0) || !isfinite(size))) {
        viz_fail("%s has nothing to show", name);
        ok = false;
    }
    Place fit = STILL;
    for (int r = 0; r < 3; r++) {
        fit.m[r * 5] = 1 / size;
        fit.m[r * 4 + 3] = -(low[r] + high[r]) * 0.5f / size;
    }
    // A bone moves when it is ever anywhere else than at rest.
    for (uint32_t b = 0; ok && b < bones; b++) {
        for (uint32_t c = 0; c < m->clip_count && !needed[b]; c++) {
            for (uint32_t f = 0; f < m->clips[c].frames && !needed[b]; f++) {
                const float *now = m->clips[c].bones + ((size_t)f * bones + b) * BONE_FLOATS;
                for (int i = 0; i < BONE_FLOATS; i++) if (fabsf(now[i] - rest[b].m[i]) > (i % 4 == 3 ? size : fabsf(rest[b].m[i]) + 1) * 1e-4f) needed[b] = true;
            }
        }
    }
    // Only those that hold something, with all that hold it together.
    bool *used = calloc(bones + 1, 1);
    ok = ok && used;
    for (size_t i = 0; ok && i < k->count; i++) {
        const Loose *l = &k->loose[i];
        bool moves = false;
        for (int w = 0; w < 4; w++) moves |= l->weights[w] > 0 && needed[l->bones[w]];
        for (int w = 0; w < 4 && moves; w++) if (l->weights[w] > 0) used[l->bones[w]] = true;
    }
    for (uint32_t b = 0; ok && b < bones; b++) place[b] = used[b] ? (int)m->bone_count++ : -1;
    if (ok && m->bone_count > MOST_BONES) {
        add_note(m, "It has %u moving parts, more than %d, so it stands still", m->bone_count, MOST_BONES);
        m->bone_count = 0;
        for (uint32_t b = 0; b < bones; b++) place[b] = -1;
    }
    for (size_t i = 0; ok && i < k->count; i++) {
        const Loose *l = &k->loose[i];
        VizCorner c = l->c;
        bool moves = false;
        for (int w = 0; w < 4; w++) moves |= l->weights[w] > 0 && place[l->bones[w]] >= 0;
        memset(c.bones, 0, sizeof c.bones);
        memset(c.weights, 0, sizeof c.weights);
        if (moves) {
            int left = 255, most = 0;
            for (int w = 0; w < 4; w++) {
                if (l->weights[w] <= 0) continue;
                c.bones[w] = (uint8_t)place[l->bones[w]];
                c.weights[w] = (uint8_t)(l->weights[w] * 255);
                left -= c.weights[w];
                if (c.weights[w] > c.weights[most]) most = w;
            }
            c.weights[most] = (uint8_t)(c.weights[most] + left);
        } else {
            float normal[3] = {0};
            for (int w = 0; w < 4; w++) {
                if (l->weights[w] <= 0) continue;
                float one[3];
                turn_normal(&rest[l->bones[w]], l->c.normal, one);
                for (int n = 0; n < 3; n++) normal[n] += one[n] * l->weights[w];
            }
            memcpy(c.normal, normal, sizeof normal);
            put_at(&fit, places[i], c.at);
        }
        m->corners[i] = c;
    }
    if (ok) {
        m->count = (uint32_t)k->count;
        // Then the bones that are left, into the same room.
        m->rest = malloc((m->bone_count + 1) * sizeof(Place));
        ok = m->rest != NULL;
        for (uint32_t b = 0; ok && b < bones; b++) if (place[b] >= 0) ((Place *)m->rest)[place[b]] = then(&fit, &rest[b]);
        for (uint32_t c = 0; ok && c < m->clip_count; c++) {
            ModelClip *clip = &m->clips[c];
            Place *less = malloc(((size_t)clip->frames * m->bone_count + 1) * sizeof(Place));
            if (!less) {
                ok = false;
                break;
            }
            for (uint32_t f = 0; f < clip->frames; f++)
                for (uint32_t b = 0; b < bones; b++) if (place[b] >= 0) less[(size_t)f * m->bone_count + (size_t)place[b]] = then(&fit, (const Place *)clip->bones + (size_t)f * bones + b);
            free(clip->bones);
            clip->bones = (float *)less;
        }
        if (!ok) viz_fail("not enough memory for the model");
    }
    free(used);
    free(places);
    free(needed);
    free(place);
    return ok;
}

bool model_reads(const char *path) {
    const char *end = strrchr(last_part(path), '.');
    if (!end) return false;
    char low[8] = {0};
    for (int i = 0; i < 7 && end[i]; i++) low[i] = end[i] >= 'A' && end[i] <= 'Z' ? (char)(end[i] + 32) : end[i];
    return strcmp(low, ".fbx") == 0 || strcmp(low, ".gltf") == 0 || strcmp(low, ".glb") == 0;
}

Model *model_read(const char *path, uint32_t most) {
    const char *name = last_part(path);
    size_t len = 0;
    void *data = read_whole(path, &len);
    if (!data) {
        viz_fail("could not read %s", name);
        return NULL;
    }
    Maker *k = calloc(1, sizeof *k);
    if (k) k->model = calloc(1, sizeof *k->model);
    bool ok = k && k->model;
    if (!ok) viz_fail("not enough memory for the model");
    else {
        k->most = (size_t)most * 3;
        snprintf(k->folder, sizeof k->folder, "%.*s", (int)(name - path), path);
        const char *end = strrchr(name, '.');
        ok = end[1] == 'f' || end[1] == 'F' ? read_fbx(k, data, len, name) : read_gltf(k, data, len, path, name);
        if (ok && k->too_many) viz_fail("%s is too detailed for a show: it has more than %u triangles", name, most);
        else if (ok && k->failed) viz_fail("not enough memory for the model");
        ok = ok && !k->too_many && !k->failed && finish(k, name);
    }
    free(data);
    Model *made = k ? k->model : NULL;
    if (k) {
        free(k->loose);
        free(k->rest);
        free(k);
    }
    if (ok) {
        // For shaders on it: how large it is before its bones move it, whatever its file measures in.
        float low[3] = {INFINITY, INFINITY, INFINITY}, high[3] = {-INFINITY, -INFINITY, -INFINITY}, across = 0;
        for (uint32_t i = 0; i < made->count; i++) for (int n = 0; n < 3; n++) low[n] = fminf(low[n], made->corners[i].at[n]), high[n] = fmaxf(high[n], made->corners[i].at[n]);
        for (int n = 0; n < 3; n++) made->middle[n] = (low[n] + high[n]) * 0.5f, across += (high[n] - low[n]) * (high[n] - low[n]);
        made->scale = across > 0 ? 2 / sqrtf(across) : 1;
        return made;
    }
    model_free(made);
    return NULL;
}

void model_let_go_of_pixels(Model *m) {
    for (uint32_t i = 0; i < m->texture_count; i++) {
        free(m->textures[i].pixels);
        m->textures[i].pixels = NULL;
    }
}

void model_free(Model *m) {
    if (!m) return;
    model_let_go_of_pixels(m);
    for (uint32_t i = 0; m->clips && i < m->clip_count; i++) free(m->clips[i].bones);
    free(m->corners);
    free(m->parts);
    free(m->textures);
    free(m->rest);
    free(m->clips);
    free(m->letters);
    free(m);
}

// The bones of one movement at a second, between two of its frames.
static void pose_of(const Model *m, float clip, float second, float *to, float share) {
    const size_t many = (size_t)m->bone_count * BONE_FLOATS;
    if (clip < 0 || clip >= (float)m->clip_count || !isfinite(second)) {
        for (size_t i = 0; i < many; i++) to[i] += m->rest[i] * share;
        return;
    }
    const ModelClip *c = &m->clips[(int)clip];
    const float at = fmaxf(0, fminf(second / c->seconds, 1)) * (float)(c->frames - 1);
    const uint32_t from = (uint32_t)at, next = from + 1 < c->frames ? from + 1 : from;
    const float part = at - (float)from, *a = c->bones + from * many, *b = c->bones + next * many;
    for (size_t i = 0; i < many; i++) to[i] += (a[i] + (b[i] - a[i]) * part) * share;
}

void model_pose(const Model *m, const float *pose, float *bones) {
    if (m->letters) {
        letters_pose(m, pose, bones);
        return;
    }
    memset(bones, 0, (size_t)m->bone_count * BONE_FLOATS * sizeof(float));
    const float mix = fmaxf(0, fminf(pose[4], 1));
    if (mix < 1) pose_of(m, pose[0], pose[1], bones, 1 - mix);
    if (mix > 0) pose_of(m, pose[2], pose[3], bones, mix);
}

uint64_t model_about(const Model *m, uint8_t *out, size_t cap) {
    char text[8192] = {0};
    size_t used = m && m->reach > 0 ? (size_t)snprintf(text, sizeof text, "reach\t%.3f\n", (double)m->reach) : 0;
    for (uint32_t i = 0; m && i < m->clip_count && used < sizeof text - 100; i++) {
        char name[64];
        snprintf(name, sizeof name, "%s", m->clips[i].name);
        for (char *c = name; *c; c++) if (*c == '\t' || *c == '\n') *c = ' ';
        used += (size_t)snprintf(text + used, sizeof text - used, "clip\t%s\t%.4f\n", name, (double)m->clips[i].seconds);
    }
    for (const char *line = m ? m->notes : ""; *line && used < sizeof text - 220;) {
        const size_t len = strcspn(line, "\n");
        used += (size_t)snprintf(text + used, sizeof text - used, "note\t%.*s\n", (int)len, line);
        line += len + (line[len] == '\n');
    }
    if (used <= cap) memcpy(out, text, used);
    return used;
}
