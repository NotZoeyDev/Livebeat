// Models with materials, textures and movements, read from fbx, gltf and glb the same way on every system. What draws
// them is each system's own; see mesh.c and mesh.m.
#pragma once
#include "viz.h"

enum { MOST_BONES = 256, ALL_BONES = 2 * MOST_BONES, BONE_FLOATS = 12, FRAMES_A_SECOND = 30, OF_COLOR = 0, OF_NORMAL, OF_SURFACE, OF_GLOW, KINDS_OF_TEXTURE, MOST_MATERIALS = 64 }; // the shaders count the same way

// Corners that share a material. `textures` are places among those of the model, -1 for none.
typedef struct {
    uint32_t first, count, material; // `material` counts among those of the model
    float color[4], glow[3];
    float metal, rough, cutoff; // `cutoff` is the least of alpha that shows, 0 for all of it
    bool clear; // whether alpha lets what is behind through
    int textures[KINDS_OF_TEXTURE];
} ModelPart;

typedef struct { uint8_t *pixels; uint32_t width, height; bool is_color; } ModelTexture; // rgba

typedef struct { char name[64]; float seconds; uint32_t frames; float *bones; bool still; } ModelClip; // `bones` for every frame; `still` if none moves

typedef struct Model {
    VizCorner *corners;
    uint32_t count;
    ModelPart *parts;
    uint32_t part_count;
    ModelTexture *textures;
    uint32_t texture_count;
    uint32_t bone_count;
    float *rest; // the bones without a movement
    ModelClip *clips;
    uint32_t clip_count;
    float *letters; // of words: where the middle of each is, which has a bone of its own
    float middle[3], scale; // brings its corners as they are in the file about as far as 1 from the middle
    float reach; // how far it goes from the middle, 0 for about 1
    char materials[MOST_MATERIALS][64]; // their names
    uint32_t material_count;
    char notes[1024]; // what is missing, a line each
} Model;

// Whether a file is for this reader, by its ending.
bool model_reads(const char *path);
// NULL and an error when it cannot be read. `path` is UTF-8. Takes at most `most` triangles.
// `moves` are files with more movements for it, a path on each line, or NULL.
Model *model_read(const char *path, const char *moves, uint32_t most);
// The bones at a moment: `pose` is a movement and its second, another one, and how far it is on the way there. Movements
// count from 0, and -1 is to stand still.
void model_pose(const Model *m, const float *pose, float *bones);
// The shapes after those the systems make themselves, from 0: cylinder, cone, capsule, soft cube, knot, star, heart,
// landscape, and the grid someone edits a room on. The caller frees them.
enum { MORE_SHAPES = 9 };
VizCorner *shape_make(uint32_t which, size_t *count);
// Words as one model without parts, a line for each of theirs. Its pose is how far the wave is, how high it goes, turns of
// each letter, how much later the next one is, how far they are apart, and their depth.
Model *letters_make(const uint8_t *font, size_t font_len, uint32_t style, const uint8_t *words, size_t len, bool fine);
void letters_pose(const Model *m, const float *pose, float *bones);
// Cuts triangles into smaller ones where they are longer than `side`, up to about `most` of them. Takes over `corners`.
VizCorner *corners_refine(VizCorner *corners, size_t *count, float side, size_t most);
// How a VIZ_DEFORM before changes the bodies after it.
typedef struct { float set[16], pose[8]; uint32_t how, other; bool has_pose; } Deforming; // `other` is what they turn into, or UINT32_MAX
static inline void take_deform(Deforming *d, const VizPass *pass, const float *more) {
    memcpy(d->set, more, sizeof pass->set);
    memcpy(d->set + 8, pass->set, sizeof pass->set);
    memcpy(d->pose, more + 8, sizeof d->pose);
    d->how = pass->target;
    d->other = pass->count ? pass->first : UINT32_MAX;
    d->has_pose = pass->second & HAS_POSE;
}
static inline void set_deform(float *set, const Deforming *d) {
    memcpy(set + DEFORM_AT, d->set, sizeof d->set);
    set[IS_DEFORMED] = 1;
    set[ALONG] = (float)(d->how & 3);
    set[ALL_LINES] = (float)(d->how >> 2 & 1);
    set[WAY] = (float)(d->how >> 3 & 3);
    set[OTHER_BONES] = MOST_BONES;
}
// How many corners to draw for `count` from `first` on of a body with `all`, while it turns into one with `other`, if any.
static inline uint32_t set_share(float *set, uint32_t first, uint32_t count, uint32_t all, uint32_t other) {
    set[OTHER_TRIS] = 0;
    if (other < 3 || count < 3 || all < 3) return count;
    const uint32_t from = (uint32_t)((uint64_t)(other / 3) * first / all), end = (uint32_t)((uint64_t)(other / 3) * (first + count) / all);
    const uint32_t start = from < other / 3 ? from : other / 3 - 1, own = count / 3, theirs = end > start ? end - start : 1;
    set[OWN_TRIS] = (float)own;
    set[OTHER_FIRST] = (float)start;
    set[OTHER_TRIS] = (float)theirs;
    return (own > theirs ? own : theirs) * 3;
}
// The bones of a body, and from MOST_BONES on those of the one it turns into. False when neither has any.
static inline bool all_bones(const Model *m, const float *pose, const Model *other, const float *other_pose, float *bones) {
    if (m && m->bone_count) model_pose(m, pose, bones);
    if (other && other->bone_count) model_pose(other, other_pose, bones + MOST_BONES * BONE_FLOATS);
    return (m && m->bone_count) || (other && other->bone_count);
}
// Frees the pixels, once the graphics card has them.
void model_let_go_of_pixels(Model *m);
void model_free(Model *m);
// Says in the settings what a part of a model looks like, and which of its pictures there are.
static inline void set_part(float *set, const ModelPart *p, bool has_drawing) {
    const float own[] = {1, p->metal, p->rough, p->cutoff, p->color[0], p->color[1], p->color[2], p->color[3], p->glow[0], p->glow[1], p->glow[2]};
    int pictures = p->clear ? 16 : 0;
    for (int i = 0; i < KINDS_OF_TEXTURE; i++) if (p->textures[i] >= 0 && !(i == OF_COLOR && has_drawing)) pictures |= 1 << i;
    memcpy(set + PART_AT, own, sizeof own);
    set[PART_AT + 11] = (float)pictures;
}
// The same for a shader that paints a body: the colour, whether there is a picture with it, and its settings. Without a
// part the colour is each copy's own.
static inline void set_skin(float *skin, const Model *m, const ModelPart *p, const float *set, const float *given, bool has_drawing) {
    const float own[] = {p ? p->color[0] : 0, p ? p->color[1] : 0, p ? p->color[2] : 0, p ? p->color[3] : -1, has_drawing ? 1 : p && p->textures[OF_COLOR] >= 0 ? 2 : 0, set[3], set[2], 0};
    memcpy(skin, own, sizeof own);
    memcpy(skin + SKIN_GIVEN, given, (SKIN_FLOATS - SKIN_GIVEN) * sizeof(float));
    const float at[] = {m ? m->middle[0] : 0, m ? m->middle[1] : 0, m ? m->middle[2] : 0, m && m->scale > 0 ? m->scale : 1};
    memcpy(skin + SKIN_PLACE, at, sizeof at);
}
// The movements and what is missing, as lines of text.
uint64_t model_about(const Model *m, uint8_t *out, size_t cap);
