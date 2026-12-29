// Bodies made of numbers alone, the same on every system: the shapes after those in mesh.c and mesh.m, and words as
// letters with a depth. Window thread only.
#include "model.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

static const float PI = 3.14159265f;
enum { ALL_SIDES = 7, MOST_LETTERS = 200, MOST_POINTS = 4096 };

typedef struct { VizCorner *all; size_t count, room; bool failed; } Corners;
typedef struct { float x, y, z; } P3;

static void add_corner(Corners *to, P3 at, P3 normal, float u, float v, uint32_t edges) {
    if (to->count == to->room) {
        const size_t room = to->room ? to->room * 2 : 1024;
        VizCorner *all = to->failed ? NULL : realloc(to->all, room * sizeof *all);
        if (!all) {
            to->failed = true;
            return;
        }
        to->all = all;
        to->room = room;
    }
    const float long_ = sqrtf(normal.x * normal.x + normal.y * normal.y + normal.z * normal.z), k = long_ > 0 ? 1 / long_ : 0;
    to->all[to->count++] = (VizCorner){.at = {at.x, at.y, at.z}, .normal = {normal.x * k, normal.y * k, normal.z * k}, .uv = {u, v}, .edges = edges};
}

// --- Shapes -------------------------------------------------------------------------------

typedef P3 (*Surface)(float u, float v, P3 *normal);

static const int SQUARE[6][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1}};

// A surface over the unit square as `across` by `down` tiles. The picture on it repeats `repeats` times around.
static void add_surface(Corners *to, int across, int down, float repeats, Surface surface) {
    for (int y = 0; y < down; y++) {
        for (int x = 0; x < across; x++) {
            for (int k = 0; k < 6; k++) {
                const float u = (float)(x + SQUARE[k][0]) / (float)across, v = (float)(y + SQUARE[k][1]) / (float)down;
                P3 normal;
                const P3 at = surface(u, v, &normal);
                add_corner(to, at, normal, u * repeats, v, ALL_SIDES);
            }
        }
    }
}

// Around the upright axis, with the middle of a picture in front.
static float turn_of(float u) { return (u - 0.25f) * 2 * PI; }

enum { AROUND = 40 };
static void add_disc(Corners *to, float radius, float y, float way) {
    for (int i = 0; i < AROUND; i++) {
        const float a = turn_of((float)i / AROUND), b = turn_of((float)(i + 1) / AROUND);
        const float at[3][2] = {{0, 0}, {sinf(a), cosf(a)}, {sinf(b), cosf(b)}};
        for (int k = 0; k < 3; k++) add_corner(to, (P3){at[k][0] * radius, y, at[k][1] * radius}, (P3){0, way, 0}, 0.5f + at[k][0] * 0.5f * 9 / 16, 0.5f + at[k][1] * 0.5f * way, ALL_SIDES);
    }
}

enum { TUBE_HIGH = 75, CONE_HIGH = 80 }; // in hundredths, half of each
static P3 tube(float u, float v, P3 *normal) {
    const float a = turn_of(u), h = TUBE_HIGH * 0.01f;
    *normal = (P3){sinf(a), 0, cosf(a)};
    return (P3){normal->x * 0.65f, h - v * 2 * h, normal->z * 0.65f};
}
static P3 cone(float u, float v, P3 *normal) {
    const float a = turn_of(u), h = CONE_HIGH * 0.01f, r = 0.85f;
    *normal = (P3){sinf(a) * 2 * h, r, cosf(a) * 2 * h};
    return (P3){sinf(a) * r * v, h - v * 2 * h, cosf(a) * r * v};
}
// Half balls take a third of the way each, the straight part the rest.
static P3 capsule(float u, float v, P3 *normal) {
    const float a = turn_of(u), r = 0.45f, h = 0.5f;
    const float b = v < 1 / 3.0f ? v * 1.5f * PI : v > 2 / 3.0f ? (v - 1 / 3.0f) * 1.5f * PI : 0.5f * PI;
    const float y = v < 1 / 3.0f ? h : v > 2 / 3.0f ? -h : h - (v - 1 / 3.0f) * 6 * h;
    *normal = (P3){sinf(b) * sinf(a), cosf(b), sinf(b) * cosf(a)};
    return (P3){normal->x * r, y + normal->y * r, normal->z * r};
}

// Twice around the middle while it goes through it three times.
static P3 knot_line(float t) {
    const float a = t * 2 * PI, r = 0.62f + 0.27f * cosf(3 * a);
    return (P3){r * cosf(2 * a), r * sinf(2 * a), 0.3f * sinf(3 * a)};
}
static P3 minus(P3 a, P3 b) { return (P3){a.x - b.x, a.y - b.y, a.z - b.z}; }
static P3 across(P3 a, P3 b) { return (P3){a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
static P3 unit(P3 a) {
    const float len = sqrtf(a.x * a.x + a.y * a.y + a.z * a.z);
    return len > 0 ? (P3){a.x / len, a.y / len, a.z / len} : a;
}
static P3 knot(float u, float v, P3 *normal) {
    // The last tile ends on the very points the first one starts from.
    const float t = u >= 1 ? 0 : u, b = (v >= 1 ? 0 : v) * 2 * PI, step = 0.002f, r = 0.15f;
    const P3 at = knot_line(t), ahead = unit(minus(knot_line(t + step), knot_line(t - step)));
    // Away from the middle of the ring it winds around, which never lies along it.
    const float a = t * 4 * PI;
    const P3 side = unit(across(ahead, (P3){at.x - 0.62f * cosf(a), at.y - 0.62f * sinf(a), at.z})), up = across(side, ahead);
    *normal = (P3){side.x * cosf(b) + up.x * sinf(b), side.y * cosf(b) + up.y * sinf(b), side.z * cosf(b) + up.z * sinf(b)};
    return (P3){at.x + normal->x * r, at.y + normal->y * r, at.z + normal->z * r};
}

// A cube whose edges are parts of a ball.
static void add_soft_cube(Corners *to) {
    const float side = 0.75f, r = 0.24f, flat = side - r;
    enum { BENDS = 4, STEPS = BENDS * 2 + 1 };
    float place[STEPS + 1];
    for (int i = 0; i <= BENDS; i++) {
        // As even around the bend as it gets.
        const float bend = r * tanf((float)(BENDS - i) / BENDS * 0.25f * PI);
        place[i] = -flat - bend;
        place[STEPS - i] = flat + bend;
    }
    for (int axis = 0; axis < 3; axis++) {
        for (int way = -1; way <= 1; way += 2) {
            for (int y = 0; y < STEPS; y++) {
                for (int x = 0; x < STEPS; x++) {
                    for (int k = 0; k < 6; k++) {
                        float p[3], n[3];
                        p[axis] = side * (float)way;
                        p[(axis + 1) % 3] = place[x + SQUARE[k][0]];
                        p[(axis + 2) % 3] = place[y + SQUARE[k][1]];
                        for (int i = 0; i < 3; i++) n[i] = p[i] - MIN(MAX(p[i], -flat), flat);
                        const P3 normal = unit((P3){n[0], n[1], n[2]});
                        const float in[3] = {MIN(MAX(p[0], -flat), flat), MIN(MAX(p[1], -flat), flat), MIN(MAX(p[2], -flat), flat)};
                        // Right and up as one sees them from outside, as on the plain cube.
                        const float right = axis == 0 ? -p[2] * (float)way : axis == 1 ? p[0] : p[0] * (float)way, up = axis == 1 ? -p[2] * (float)way : p[1];
                        add_corner(to, (P3){in[0] + normal.x * r, in[1] + normal.y * r, in[2] + normal.z * r}, normal, 0.5f + right / side * 0.5f * 9 / 16, 0.5f - up / side * 0.5f, ALL_SIDES);
                    }
                }
            }
        }
    }
}

// Hills on both sides of a flat way that goes far back. They are the same again every 10, so there it can begin anew.
static float height_at(float x, float z) {
    const float a = z * 2 * PI / 10, sides = MIN(MAX((fabsf(x) - 0.9f) / 2.4f, 0), 1);
    const float hills = 0.55f + 0.28f * sinf(x * 1.7f + 2 * a) * cosf(3 * a - x) + 0.22f * sinf(x * 2.9f - 5 * a + 1) + 0.14f * cosf(x * 5.3f + 8 * a) + 0.08f * sinf(9.1f * x - 13 * a);
    return sides * sides * (3 - 2 * sides) * MAX(hills, 0.05f) * 1.6f;
}
static float hills_from;
static P3 landscape(float u, float v, P3 *normal) {
    const float x = (u * 2 - 1) * 5, z = v * 10, d = 0.05f;
    *normal = (P3){height_at(x - d, z) - height_at(x + d, z), 2 * d, height_at(x, z - d) - height_at(x, z + d)};
    return (P3){x, height_at(x, z), z + hills_from};
}

// --- Flat outlines with a depth -----------------------------------------------------------

typedef struct { float x, y; bool starts; } Point;
typedef struct { float x0, y0, x1, y1; int way; } Line; // y0 < y1
typedef struct { float low, high; int way; } Crossing; // where a line is at both ends of a band

static int by_value(const void *a, const void *b) { const float x = *(const float *)a, y = *(const float *)b; return (x > y) - (x < y); }
static int by_middle(const void *a, const void *b) {
    const Crossing *p = a, *q = b;
    const float x = p->low + p->high, y = q->low + q->high;
    return (x > y) - (x < y);
}
static float line_at(const Line *l, float y) { return y <= l->y0 ? l->x0 : y >= l->y1 ? l->x1 : l->x0 + (l->x1 - l->x0) * (y - l->y0) / (l->y1 - l->y0); }

// How a picture lies on an outline: its middle, and how large a half of it is.
typedef struct { float x, y, wide, high; } Lies;

// One piece of the front or the back, with the sides that are part of the outline.
static void add_piece(Corners *to, const float (*at)[2], float z, Lies on, bool bottom, bool right, bool top, bool left) {
    static const int order[2][3] = {{0, 1, 2}, {0, 2, 3}};
    // Bit k is the side across from corner k.
    const uint32_t edges[2] = {(uint32_t)(right | bottom << 2), (uint32_t)(top | left << 1)};
    for (int t = 0; t < 2; t++) {
        const float *a = at[order[t][0]], *b = at[order[t][1]], *c = at[order[t][2]];
        if (fabsf((b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])) < 1e-9f) continue;
        for (int k = 0; k < 3; k++) {
            const float *p = at[order[t][k]];
            add_corner(to, (P3){p[0], p[1], z}, (P3){0, 0, z}, 0.5f + (p[0] - on.x) / on.wide * 0.5f, 0.5f - (p[1] - on.y) / on.high * 0.5f, edges[t]);
        }
    }
}

// Whether the outline has a level line at `y` over all from `x0` to `x1`.
static bool has_level(const Point *points, const uint32_t *next, uint32_t count, float y, float x0, float x1) {
    for (uint32_t i = 0; i < count; i++) {
        const Point *a = &points[i], *b = &points[next[i]];
        if (a->y == y && b->y == y && MIN(a->x, b->x) <= x0 + 1e-5f && MAX(a->x, b->x) >= x1 - 1e-5f) return true;
    }
    return false;
}

// Closed outlines, filled where they wind around at all, from `depth` behind the middle to as much in front of it.
static void add_solid(Corners *to, const Point *points, uint32_t count, float depth, Lies on) {
    if (count < 3) return;
    uint32_t *next = malloc(count * sizeof *next), *before = malloc(count * sizeof *before);
    Line *lines = malloc(count * sizeof *lines);
    Crossing *crossings = malloc(count * sizeof *crossings);
    float *ys = NULL, *cuts = malloc((count + 1) * sizeof *cuts);
    size_t y_count = 0, y_room = count;
    ys = malloc(y_room * sizeof *ys);
    if (!next || !before || !lines || !crossings || !cuts || !ys) {
        to->failed = true;
        goto done;
    }
    for (uint32_t i = 0, first = 0; i < count; i++) {
        if (points[i].starts) first = i;
        const bool ends = i + 1 == count || points[i + 1].starts;
        next[i] = ends ? first : i + 1;
        before[next[i]] = i;
    }
    uint32_t line_count = 0;
    for (uint32_t i = 0; i < count; i++) {
        const Point *a = &points[i], *b = &points[next[i]];
        ys[y_count++] = a->y;
        if (a->y < b->y) lines[line_count++] = (Line){a->x, a->y, b->x, b->y, 1};
        else if (a->y > b->y) lines[line_count++] = (Line){b->x, b->y, a->x, a->y, -1};
    }
    // Some fonts let the parts of a letter overlap.
    for (uint32_t i = 0; i < line_count; i++) {
        for (uint32_t k = i + 1; k < line_count; k++) {
            const Line *a = &lines[i], *b = &lines[k];
            const float low = MAX(a->y0, b->y0), high = MIN(a->y1, b->y1);
            if (high <= low || MAX(a->x0, a->x1) < MIN(b->x0, b->x1) || MAX(b->x0, b->x1) < MIN(a->x0, a->x1)) continue;
            const float from = line_at(a, low) - line_at(b, low), till = line_at(a, high) - line_at(b, high);
            if (fabsf(from) < 1e-6f || fabsf(till) < 1e-6f || (from < 0) == (till < 0)) continue;
            if (y_count == y_room) {
                float *larger = realloc(ys, y_room * 2 * sizeof *ys);
                if (!larger) {
                    to->failed = true;
                    goto done;
                }
                ys = larger;
                y_room *= 2;
            }
            ys[y_count++] = low + (high - low) * from / (from - till);
        }
    }
    qsort(ys, y_count, sizeof *ys, by_value);
    // The front and the back in level bands, in which no two lines cross.
    for (size_t i = 0; i + 1 < y_count; i++) {
        const float low = ys[i], high = ys[i + 1], middle = (low + high) * 0.5f;
        if (high - low < 1e-6f) continue;
        uint32_t n = 0;
        for (uint32_t k = 0; k < line_count; k++) if (lines[k].y0 < middle && lines[k].y1 > middle) crossings[n++] = (Crossing){line_at(&lines[k], low), line_at(&lines[k], high), lines[k].way};
        qsort(crossings, n, sizeof *crossings, by_middle);
        int around = 0;
        for (uint32_t k = 0, from = 0; k < n; k++) {
            const int was = around;
            around += crossings[k].way;
            if (was == 0) from = k;
            if (around != 0 || was == 0) continue;
            const Crossing a = crossings[from], b = crossings[k];
            // Where a level line of the outline ends, the piece does too, so each has a whole side of it or none.
            uint32_t cut = 0;
            for (uint32_t p = 0; p < count; p++) {
                const Point *at = &points[p];
                const bool is_level = points[next[p]].y == at->y || points[before[p]].y == at->y;
                if (is_level && (at->y == low || at->y == high) && at->x > MAX(a.low, a.high) + 1e-5f && at->x < MIN(b.low, b.high) - 1e-5f) cuts[cut++] = at->x;
            }
            qsort(cuts, cut, sizeof *cuts, by_value);
            for (uint32_t c = 0; c <= cut; c++) {
                const float left[2] = {c ? cuts[c - 1] : a.low, c ? cuts[c - 1] : a.high}, right[2] = {c < cut ? cuts[c] : b.low, c < cut ? cuts[c] : b.high};
                if (right[0] - left[0] < 1e-6f && right[1] - left[1] < 1e-6f) continue;
                const float at[4][2] = {{left[0], low}, {right[0], low}, {right[1], high}, {left[1], high}};
                const bool under = has_level(points, next, count, low, left[0], right[0]), over = has_level(points, next, count, high, left[1], right[1]);
                for (int side = -1; side <= 1; side += 2) add_piece(to, at, depth * (float)side, on, under, c == cut, over, c == 0);
            }
        }
    }
    // The sides. Bends are round in the light, corners are not.
    for (uint32_t i = 0; i < count; i++) {
        const Point ends[4] = {points[before[i]], points[i], points[next[i]], points[next[next[i]]]};
        P3 normals[3];
        for (int k = 0; k < 3; k++) normals[k] = unit((P3){ends[k + 1].y - ends[k].y, ends[k].x - ends[k + 1].x, 0});
        const P3 own = normals[1];
        if (own.x == 0 && own.y == 0) continue;
        const bool bends[2] = {own.x * normals[0].x + own.y * normals[0].y > 0.8f, own.x * normals[2].x + own.y * normals[2].y > 0.8f};
        const P3 at_start = bends[0] ? (P3){own.x + normals[0].x, own.y + normals[0].y, 0} : own, at_end = bends[1] ? (P3){own.x + normals[2].x, own.y + normals[2].y, 0} : own;
        for (int k = 0; k < 6; k++) {
            const bool end = SQUARE[k][0], front = SQUARE[k][1];
            const Point *p = &ends[end ? 2 : 1];
            // Across from corner 0, 1 and 2: the end, the line between the halves, the back; and the front, the start, that line.
            const uint32_t edges = k < 3 ? (uint32_t)(!bends[1] | 4) : (uint32_t)(1 | !bends[0] << 1);
            add_corner(to, (P3){p->x, p->y, front ? depth : -depth}, end ? at_end : at_start, 0.5f + (p->x - on.x) / on.wide * 0.5f, 0.5f - (p->y - on.y) / on.high * 0.5f, edges);
        }
    }
done:
    free(next);
    free(before);
    free(lines);
    free(crossings);
    free(cuts);
    free(ys);
}

static void add_star(Corners *to) {
    Point at[10];
    for (int i = 0; i < 10; i++) {
        const float a = (float)i * 0.2f * PI, r = i % 2 ? 0.45f : 1.0f;
        at[i] = (Point){sinf(a) * r, cosf(a) * r, i == 0};
    }
    add_solid(to, at, 10, 0.22f, (Lies){0, 0, 16 / 9.0f, 1});
}

static void add_heart(Corners *to) {
    enum { STEPS = 64 };
    Point at[STEPS];
    for (int i = 0; i < STEPS; i++) {
        const float a = (float)i / STEPS * 2 * PI, s = sinf(a);
        at[i] = (Point){16 * s * s * s / 17, (13 * cosf(a) - 5 * cosf(2 * a) - 2 * cosf(3 * a) - cosf(4 * a) + 2.5f) / 17, i == 0};
    }
    add_solid(to, at, STEPS, 0.25f, (Lies){0, 0, 16 / 9.0f, 1});
}

VizCorner *shape_make(uint32_t which, size_t *count) {
    Corners to = {0};
    switch (which) {
        case 0:
            add_surface(&to, AROUND, 1, 2, tube);
            add_disc(&to, 0.65f, TUBE_HIGH * 0.01f, 1);
            add_disc(&to, 0.65f, -TUBE_HIGH * 0.01f, -1);
            break;
        case 1:
            add_surface(&to, AROUND, 8, 2, cone);
            add_disc(&to, 0.85f, -CONE_HIGH * 0.01f, -1);
            break;
        case 2: add_surface(&to, 32, 18, 2, capsule); break;
        case 3: add_soft_cube(&to); break;
        case 4: add_surface(&to, 160, 14, 8, knot); break;
        case 5: add_star(&to); break;
        case 6: add_heart(&to); break;
        case 8:
            // Tiles with a hair between them, or the lines where flat ones meet would not show.
            for (int i = 0; i < 100; i++) {
                const float x = (float)(i % 10 - 5), z = (float)(i / 10 - 5), end = 0.998f;
                for (int k = 0; k < 6; k++) add_corner(&to, (P3){x + (float)SQUARE[k][0] * end, 0, z + (float)SQUARE[k][1] * end}, (P3){0, 1, 0}, 0, 0, ALL_SIDES);
            }
            break;
        default:
            for (int i = 0; i < 6; i++) {
                hills_from = (float)(-50 + i * 10);
                add_surface(&to, 32, 32, 1, landscape);
            }
            break;
    }
    *count = to.count;
    if (to.failed) {
        free(to.all);
        return NULL;
    }
    return to.all;
}

VizCorner *corners_refine(VizCorner *corners, size_t *count, float side, size_t most) {
    const size_t old = *count / 3;
    float longest = 0;
    for (size_t t = 0; t < old; t++) {
        for (int k = 0; k < 3; k++) {
            const float *a = corners[t * 3 + (size_t)k].at, *b = corners[t * 3 + (size_t)(k + 1) % 3].at;
            longest = MAX(longest, sqrtf((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2])));
        }
    }
    // All alike, or there would be gaps between neighbours.
    const size_t parts = old ? MAX(MIN((size_t)ceilf(longest / side), (size_t)sqrt((double)most / (double)old)), 1) : 1;
    if (parts == 1) return corners;
    VizCorner *all = malloc(old * parts * parts * 3 * sizeof *all), *to = all;
    if (!all) return corners;
    for (size_t t = 0; t < old; t++) {
        const VizCorner *from = &corners[t * 3];
        for (size_t row = 0; row < parts; row++) {
            for (size_t i = 0; i < 2 * row + 1; i++) {
                // Counted from corner 0 down to the side across from it.
                const size_t half = i / 2;
                const size_t places[2][3][2] = {{{row, half}, {row + 1, half}, {row + 1, half + 1}}, {{row, half}, {row + 1, half + 1}, {row, half + 1}}};
                const size_t (*three)[2] = places[i % 2];
                float shares[3][3];
                for (int k = 0; k < 3; k++) {
                    shares[k][0] = (float)(parts - three[k][0]) / (float)parts;
                    shares[k][1] = (float)(three[k][0] - three[k][1]) / (float)parts;
                    shares[k][2] = (float)three[k][1] / (float)parts;
                }
                uint32_t edges = 0;
                for (int k = 0; k < 3; k++) {
                    // A side shows when it is part of one that did.
                    for (int s = 0; s < 3; s++) if (shares[(k + 1) % 3][s] == 0 && shares[(k + 2) % 3][s] == 0 && from->edges >> s & 1) edges |= 1u << k;
                }
                for (int k = 0; k < 3; k++) {
                    // Those on a side come out the same for both that share it, whichever way round they are.
                    VizCorner c = from[0];
                    for (int n = 0; n < 3; n++) {
                        c.at[n] = from[0].at[n] * shares[k][0] + from[1].at[n] * shares[k][1] + from[2].at[n] * shares[k][2];
                        c.normal[n] = from[0].normal[n] * shares[k][0] + from[1].normal[n] * shares[k][1] + from[2].normal[n] * shares[k][2];
                        if (n < 2) c.uv[n] = from[0].uv[n] * shares[k][0] + from[1].uv[n] * shares[k][1] + from[2].uv[n] * shares[k][2];
                    }
                    c.edges = edges;
                    *to++ = c;
                }
            }
        }
    }
    free(corners);
    *count = old * parts * parts * 3;
    return all;
}

// --- Words --------------------------------------------------------------------------------

static size_t letter_bytes(uint8_t first) { return first < 0x80 ? 1 : first >= 0xF0 ? 4 : first >= 0xE0 ? 3 : first >= 0xC0 ? 2 : 1; }

Model *letters_make(const uint8_t *font, size_t font_len, uint32_t style, const uint8_t *words, size_t len, bool fine) {
    static const float SIZE = 1.4f, APART = 1.15f; // how large a letter is, and how far apart lines are in sizes of the font
    Model *m = calloc(1, sizeof *m);
    float *outline = malloc(MOST_POINTS * 3 * sizeof *outline), *places = malloc((len + 1) * 2 * sizeof *places);
    Point *points = malloc(MOST_POINTS * sizeof *points);
    Corners to = {0};
    bool ok = m && outline && places && points && (m->letters = calloc(MOST_LETTERS * 2, sizeof(float)));
    if (!ok) viz_fail("not enough memory for the words");
    uint32_t lines = 1;
    for (size_t i = 0; i < len; i++) lines += words[i] == '\n';
    // The widest line says how large a picture on all of them is.
    float wide = 0;
    for (int round = 0; ok && round < 2; round++) {
        const float high = (float)(lines - 1) * APART * 0.5f + 0.5f, half = MAX(MAX(wide * 0.5f, high * 16 / 9), 0.01f) * SIZE;
        uint32_t line = 0;
        for (size_t from = 0; ok && from <= len; line++) {
            size_t end = from;
            while (end < len && words[end] != '\n') end++;
            const uint64_t count = end > from ? viz_font_measure(font, font_len, style, words + from, end - from, places, (len + 1) * 2) : 0;
            if (count == UINT64_MAX) {
                ok = false;
                break;
            }
            const float width = count ? places[count * 2 - 2] + places[count * 2 - 1] : 0;
            wide = MAX(wide, width);
            const float y = ((float)(lines - 1) * 0.5f - (float)line) * APART * SIZE;
            for (uint64_t i = 0; round == 1 && i < count && from < end; i++) {
                const size_t bytes = MIN(letter_bytes(words[from]), end - from);
                const uint32_t found = (uint32_t)viz_font_outline(font, font_len, style, words + from, bytes, outline, MOST_POINTS * 3);
                from += bytes;
                if (found == 0) continue; // a space
                if (m->bone_count == MOST_LETTERS) {
                    viz_fail("3D text can have %d letters", MOST_LETTERS);
                    ok = false;
                    break;
                }
                const float x = (places[i * 2] + places[i * 2 + 1] * 0.5f - width * 0.5f) * SIZE;
                uint32_t kept = 0;
                bool starts = false;
                uint32_t first = 0;
                for (uint32_t k = 0; k < found; k++) {
                    const Point p = {outline[k * 3] * SIZE + x, outline[k * 3 + 1] * SIZE + y, outline[k * 3 + 2] > 0};
                    starts = starts || p.starts;
                    if (p.starts) {
                        // Fonts often end a loop with the point it started from.
                        if (kept > first + 1 && points[kept - 1].x == points[first].x && points[kept - 1].y == points[first].y) kept--;
                        first = kept;
                    }
                    if (!starts && kept > first && points[kept - 1].x == p.x && points[kept - 1].y == p.y) continue;
                    points[kept] = p;
                    points[kept++].starts = starts;
                    starts = false;
                }
                if (kept > first + 1 && points[kept - 1].x == points[first].x && points[kept - 1].y == points[first].y) kept--;
                const size_t begin = to.count;
                add_solid(&to, points, kept, 0.5f, (Lies){0, 0, half, half * 9 / 16});
                for (size_t k = begin; k < to.count; k++) {
                    to.all[k].bones[0] = (uint8_t)m->bone_count;
                    to.all[k].weights[0] = 255;
                }
                m->letters[m->bone_count * 2] = x;
                m->letters[m->bone_count * 2 + 1] = y;
                m->bone_count++;
            }
            from = end + 1;
        }
        if (m) m->reach = sqrtf(wide * wide * 0.25f + high * high) * SIZE;
    }
    if (ok && to.count == 0 && !to.failed) {
        viz_fail("no words to show");
        ok = false;
    }
    if (ok && to.failed) viz_fail("not enough memory for the words");
    ok = ok && !to.failed;
    free(outline);
    free(places);
    free(points);
    if (!ok) {
        free(to.all);
        model_free(m);
        return NULL;
    }
    m->corners = fine ? corners_refine(to.all, &to.count, 0.1f, 90000) : to.all;
    m->count = (uint32_t)to.count;
    return m;
}

void letters_pose(const Model *m, const float *pose, float *bones) {
    const float phase = pose[0], wave = pose[1], twist = pose[2], lag = pose[3], apart = 1 + pose[4], depth = pose[5];
    for (uint32_t i = 0; i < m->bone_count; i++) {
        const float x = m->letters[i * 2], y = m->letters[i * 2 + 1], late = (float)i * lag;
        // Letters that do not turn at all are not late either.
        const float turns = twist - late * MIN(fabsf(twist), 1), a = (turns - floorf(turns)) * 2 * PI;
        const float up = wave * sinf((phase - late) * 2 * PI);
        const float all[BONE_FLOATS] = {cosf(a), 0, sinf(a) * depth, x * apart - cosf(a) * x, 0, 1, 0, up + y * (apart - 1), -sinf(a), 0, cosf(a) * depth, sinf(a) * x};
        memcpy(bones + i * BONE_FLOATS, all, sizeof all);
    }
}
