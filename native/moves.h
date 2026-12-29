// Movements from other files: whose skeleton is whose, and what Unity's animation files say. Shared by all systems.
#pragma once
#include "model.h"

// A matrix as three rows of four; the last one is always 0 0 0 1.
typedef struct { float m[12]; } Place;
typedef struct { float x, y, z; } Vec;
typedef struct { float x, y, z, w; } Turn;

// Where a node is when nothing moves. Those above come first in `order`.
typedef struct { char name[96]; int parent; Place local, world; } Node;
typedef struct { Node *nodes; uint32_t count, *order; } Skeleton;
bool skeleton_make(Skeleton *s, uint32_t count);
void skeleton_ready(Skeleton *s); // once names, parents and `world` are filled in
void skeleton_free(Skeleton *s);

// A movement as another file has it: for each frame how every node is turned and where it is, in its own room.
typedef struct { char name[64]; float seconds; uint32_t frames; Turn *turns; Vec *places; } Sampled;

Place place_then(const Place *a, const Place *b); // first b, then a
Turn turn_of_place(const Place *p);

// How the nodes of one skeleton follow another one.
typedef struct Follows Follows;
Follows *follows_make(const Skeleton *to, const Skeleton *from);
void follows_free(Follows *f);
uint32_t follows_count(const Follows *f); // how many nodes follow at all
// Where all nodes of `to` are in one frame.
void follows_pose(const Follows *f, const Sampled *clip, uint32_t frame, Place *worlds);

// Reads a Unity animation for this skeleton. The caller frees `bones`, which has the place of every node in every frame.
// False with a reason in `why`.
typedef struct { char name[64]; float seconds; uint32_t frames; Place *worlds; } UnityClip;
bool unity_read(const Skeleton *to, const char *text, const char *name, float most_seconds, UnityClip *clip, char *why, size_t cap);
