// Models with materials, textures and movements, read from fbx, gltf and glb the same way on every system. What draws
// them is each system's own; see mesh.c and mesh.m.
#pragma once
#include "viz.h"

enum { MOST_BONES = 256, BONE_FLOATS = 12, FRAMES_A_SECOND = 30, OF_COLOR = 0, OF_NORMAL, OF_SURFACE, OF_GLOW, KINDS_OF_TEXTURE }; // the shaders count the same way

// Corners that share a material. `textures` are places among those of the model, -1 for none.
typedef struct {
    uint32_t first, count;
    float color[4], glow[3];
    float metal, rough, cutoff; // `cutoff` is the least of alpha that shows, 0 for all of it
    bool clear; // whether alpha lets what is behind through
    int textures[KINDS_OF_TEXTURE];
} ModelPart;

typedef struct { uint8_t *pixels; uint32_t width, height; bool is_color; } ModelTexture; // rgba

typedef struct { char name[64]; float seconds; uint32_t frames; float *bones; } ModelClip; // `bones` for every frame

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
    char notes[1024]; // what is missing, a line each
} Model;

// Whether a file is for this reader, by its ending.
bool model_reads(const char *path);
// NULL and an error when it cannot be read. `path` is UTF-8. Takes at most `most` triangles.
Model *model_read(const char *path, uint32_t most);
// Frees the pixels, once the graphics card has them.
void model_let_go_of_pixels(Model *m);
void model_free(Model *m);
// The bones at a moment: `pose` is a movement and its second, another one, and how far it is on the way there. Movements
// count from 0, and -1 is to stand still.
void model_pose(const Model *m, const float *pose, float *bones);
// Says in the settings what a part of a model looks like, and which of its pictures there are.
static inline void set_part(float *set, const ModelPart *p, bool has_drawing) {
    const float own[] = {1, p->metal, p->rough, p->cutoff, p->color[0], p->color[1], p->color[2], p->color[3], p->glow[0], p->glow[1], p->glow[2]};
    int pictures = p->clear ? 16 : 0;
    for (int i = 0; i < KINDS_OF_TEXTURE; i++) if (p->textures[i] >= 0 && !(i == OF_COLOR && has_drawing)) pictures |= 1 << i;
    memcpy(set + PART_AT, own, sizeof own);
    set[PART_AT + 11] = (float)pictures;
}
// The movements and what is missing, as lines of text.
uint64_t model_about(const Model *m, uint8_t *out, size_t cap);
