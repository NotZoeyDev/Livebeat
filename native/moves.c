// Movements made for one skeleton, on another. Bones are matched by their names, or by what they are in a body; those of
// Unity's humanoid clips do not name any and only say how far each muscle is.
#include "moves.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const float DEGREE = 0.017453292f;

// --- Turning ------------------------------------------------------------------------------

static Vec v3(float x, float y, float z) { return (Vec){x, y, z}; }
static Vec plus(Vec a, Vec b, float k) { return v3(a.x + b.x * k, a.y + b.y * k, a.z + b.z * k); }
static float dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static Vec cross(Vec a, Vec b) { return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
static float length(Vec a) { return sqrtf(dot(a, a)); }
static Vec unit(Vec a) { const float l = length(a); return l > 1e-9f ? v3(a.x / l, a.y / l, a.z / l) : v3(0, 0, 0); }

static const Turn NO_TURN = {0, 0, 0, 1};
static Turn turned(Turn a, Turn b) { // first b, then a
    return (Turn){a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
static Turn back(Turn a) { return (Turn){-a.x, -a.y, -a.z, a.w}; }
static Turn unit_turn(Turn a) {
    const float l = sqrtf(a.x * a.x + a.y * a.y + a.z * a.z + a.w * a.w);
    return l > 1e-9f ? (Turn){a.x / l, a.y / l, a.z / l, a.w / l} : NO_TURN;
}
static Vec turn_vec(Turn q, Vec v) {
    const Vec u = v3(q.x, q.y, q.z), t = cross(u, v);
    return plus(plus(v, t, 2 * q.w), cross(u, t), 2);
}
// By as many radians as the vector is long, around it.
static Turn around(Vec v) {
    const float a = length(v), s = a > 1e-7f ? sinf(a / 2) / a : 0.5f;
    return (Turn){v.x * s, v.y * s, v.z * s, cosf(a / 2)};
}
// The shortest one from one direction to another.
static Turn from_to(Vec a, Vec b) {
    a = unit(a), b = unit(b);
    const float d = dot(a, b);
    if (d < -0.9999f || length(a) < 0.5f || length(b) < 0.5f) return NO_TURN;
    const Vec c = cross(a, b);
    return unit_turn((Turn){c.x, c.y, c.z, 1 + d});
}
static Turn from_axes(Vec x, Vec y, Vec z) {
    const float m[3][3] = {{x.x, y.x, z.x}, {x.y, y.y, z.y}, {x.z, y.z, z.z}}, t = m[0][0] + m[1][1] + m[2][2];
    Turn q;
    if (t > 0) q = (Turn){m[2][1] - m[1][2], m[0][2] - m[2][0], m[1][0] - m[0][1], 1 + t};
    else if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) q = (Turn){1 + m[0][0] - m[1][1] - m[2][2], m[0][1] + m[1][0], m[0][2] + m[2][0], m[2][1] - m[1][2]};
    else if (m[1][1] > m[2][2]) q = (Turn){m[0][1] + m[1][0], 1 + m[1][1] - m[0][0] - m[2][2], m[1][2] + m[2][1], m[0][2] - m[2][0]};
    else q = (Turn){m[0][2] + m[2][0], m[1][2] + m[2][1], 1 + m[2][2] - m[0][0] - m[1][1], m[1][0] - m[0][1]};
    return unit_turn(q);
}

Place place_then(const Place *a, const Place *b) {
    Place out;
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 4; c++)
            out.m[r * 4 + c] = a->m[r * 4] * b->m[c] + a->m[r * 4 + 1] * b->m[4 + c] + a->m[r * 4 + 2] * b->m[8 + c] + (c == 3 ? a->m[r * 4 + 3] : 0);
    return out;
}
static Vec spot(const Place *p) { return v3(p->m[3], p->m[7], p->m[11]); }
static Vec column(const Place *p, int c) { return v3(p->m[c], p->m[4 + c], p->m[8 + c]); }
Turn turn_of_place(const Place *p) {
    Vec x = unit(column(p, 0)), y = column(p, 1), z = column(p, 2);
    // One that is mirrored turns like the other half of its pair.
    if (dot(cross(x, y), z) < 0) x = v3(-x.x, -x.y, -x.z);
    y = unit(plus(y, x, -dot(x, y)));
    return from_axes(x, y, cross(x, y));
}
// The same thing turned by `by` around itself and put to `at`.
static Place moved(const Place *rest, Turn by, Vec at) {
    Place out;
    for (int c = 0; c < 3; c++) {
        const Vec v = turn_vec(by, column(rest, c));
        out.m[c] = v.x, out.m[4 + c] = v.y, out.m[8 + c] = v.z;
    }
    out.m[3] = at.x, out.m[7] = at.y, out.m[11] = at.z;
    return out;
}
// The way back. False for one that is flat.
static bool undone(const Place *p, Place *out) {
    const Vec x = column(p, 0), y = column(p, 1), z = column(p, 2), a = cross(y, z), b = cross(z, x), c = cross(x, y), at = spot(p);
    const float d = dot(x, a);
    if (fabsf(d) < 1e-20f) return false;
    const Vec rows[3] = {a, b, c};
    for (int r = 0; r < 3; r++) {
        const Vec v = v3(rows[r].x / d, rows[r].y / d, rows[r].z / d);
        out->m[r * 4] = v.x, out->m[r * 4 + 1] = v.y, out->m[r * 4 + 2] = v.z, out->m[r * 4 + 3] = -dot(v, at);
    }
    return true;
}

// --- Skeletons ----------------------------------------------------------------------------

bool skeleton_make(Skeleton *s, uint32_t count) {
    *s = (Skeleton){.nodes = calloc(count + 1, sizeof *s->nodes), .count = count, .order = calloc(count + 1, sizeof *s->order)};
    return s->nodes && s->order;
}
void skeleton_free(Skeleton *s) {
    free(s->nodes);
    free(s->order);
    *s = (Skeleton){0};
}
void skeleton_ready(Skeleton *s) {
    uint32_t done = 0;
    // Layer by layer. A node that is above itself would never come, so the rounds are counted.
    for (uint32_t depth = 0; depth < 512 && done < s->count; depth++) {
        for (uint32_t i = 0; i < s->count; i++) {
            uint32_t above = 0;
            for (int p = s->nodes[i].parent; p >= 0 && above <= depth; p = s->nodes[p].parent) above++;
            if (above == depth) s->order[done++] = i;
        }
    }
    s->count = done == s->count ? done : 0;
    for (uint32_t i = 0; i < s->count; i++) {
        Node *n = &s->nodes[i];
        Place up;
        n->local = n->parent >= 0 && undone(&s->nodes[n->parent].world, &up) ? place_then(&up, &n->world) : n->world;
    }
}

// What a bone is in a body. The left ones, then the right ones.
enum { HIPS, SPINE, CHEST, UPPER_CHEST, NECK, HEAD, SIDES, SHOULDER = SIDES, UPPER_ARM, LOWER_ARM, HAND, UPPER_LEG, LOWER_LEG, FOOT, TOES, FINGERS, EACH_SIDE = 8 + 15, ROLES = SIDES + 2 * EACH_SIDE };
static int right_of(int role) { return role + EACH_SIDE; }

// The name without what a program puts before it.
static const char *own_name(const char *name) {
    const char *own = name;
    for (const char *c = name; *c; c++) if ((*c == ':' || *c == '|' || *c == '/') && c[1]) own = c + 1;
    return own;
}
static bool has(const char *text, const char *part) { return strstr(text, part) != NULL; }

// -1 for anything else, such as hair, or bones that only help others. Spines are all SPINE at first.
static int role_named(const char *name) {
    char parts[128], text[128];
    size_t n = 0, m = 0;
    const char *own = own_name(name);
    for (const char *c = own; *c && n < sizeof parts - 3; c++) {
        // A small letter before a large one ends a word, as does anything that is no letter or number.
        if (isalnum((unsigned char)*c)) {
            if (c > own && isupper((unsigned char)*c) && islower((unsigned char)c[-1])) parts[n++] = ' ';
            parts[n++] = (char)tolower((unsigned char)*c);
        } else if (n && parts[n - 1] != ' ') parts[n++] = ' ';
    }
    while (n && parts[n - 1] == ' ') n--;
    parts[n] = 0;
    int side = -1;
    for (char *w = parts; *w;) {
        size_t len = strcspn(w, " ");
        const bool left = (len == 1 && w[0] == 'l') || strncmp(w, "left", 4) == 0, right = (len == 1 && w[0] == 'r') || strncmp(w, "right", 5) == 0;
        size_t skip = len == 1 ? 1 : left ? 4 : right ? 5 : 0;
        if (left || right) side = right; else skip = 0;
        memcpy(text + m, w + skip, len - skip);
        m += len - skip;
        w += len + (w[len] == ' ');
    }
    text[m] = 0;
    static const char *const helpers[] = {"twist", "roll", "ik", "pole", "end", "nub", "tip", "target", "helper", "jiggle", "phys", "collider", "breast", "skirt", "hair", "sleeve", "ribbon", "ear", "tail", "eye", "jaw", "tongue", "top"};
    for (size_t i = 0; i < sizeof helpers / sizeof *helpers; i++) if (has(text, helpers[i]) && !(i == 17 && has(text, "forearm"))) return -1;
    int role = -1;
    static const char *const fingers[5][2] = {{"thumb", "thumb"}, {"index", "index"}, {"middle", "mid"}, {"ring", "ring"}, {"little", "pinky"}};
    for (int f = 0; f < 5 && role < 0; f++) {
        if (!has(text, fingers[f][0]) && !has(text, fingers[f][1])) continue;
        const char last = m ? text[m - 1] : 0;
        const int part = has(text, "prox") ? 0 : has(text, "inter") ? 1 : has(text, "dist") ? 2 : last >= '1' && last <= '3' ? last - '1' : -1;
        if (part < 0) return -1;
        role = FINGERS + f * 3 + part;
    }
    if (role < 0) {
        if (has(text, "hips") || has(text, "pelvis") || strcmp(text, "hip") == 0) return HIPS;
        if (has(text, "upperchest")) return UPPER_CHEST;
        if (has(text, "chest")) return CHEST;
        if (has(text, "spine")) return SPINE;
        if (has(text, "neck")) return NECK;
        if (m >= 4 && strcmp(text + m - 4, "head") == 0) return HEAD;
        role = has(text, "shoulder") || has(text, "clavicle") || has(text, "collar") ? SHOULDER
             : has(text, "forearm") || has(text, "lowerarm") || has(text, "lowarm") || has(text, "elbow") ? LOWER_ARM
             : has(text, "arm") && !has(text, "armature") ? UPPER_ARM
             : has(text, "hand") || has(text, "wrist") ? HAND
             : has(text, "upleg") || has(text, "upperleg") || has(text, "thigh") ? UPPER_LEG
             : has(text, "toe") ? TOES
             : has(text, "foot") || has(text, "ankle") ? FOOT
             : has(text, "leg") || has(text, "calf") || has(text, "shin") || has(text, "knee") ? LOWER_LEG : -1;
    }
    // Those come in pairs.
    return role < 0 || side < 0 ? -1 : side ? right_of(role) : role;
}

typedef struct {
    int nodes[ROLES]; // -1 without one
    Turn facing; // from a body that looks along z, with its left at x, to this one
    float tall; // from the feet to the hips, 0 without either
    bool is_body;
} Body3;

static Body3 body_of(const Skeleton *s) {
    Body3 b = {.facing = NO_TURN};
    for (int r = 0; r < ROLES; r++) b.nodes[r] = -1;
    int spines[8], spine_count = 0;
    for (uint32_t k = 0; k < s->count; k++) {
        const uint32_t i = s->order[k];
        const int role = role_named(s->nodes[i].name);
        if (role == SPINE) {
            if (spine_count < 8) spines[spine_count++] = (int)i;
        } else if (role >= 0 && b.nodes[role] < 0) b.nodes[role] = (int)i;
    }
    // Some count their spines, others have a name for each. The last one counted is the chest.
    if (spine_count) b.nodes[SPINE] = spines[0];
    if (spine_count > 1 && b.nodes[CHEST] < 0) b.nodes[CHEST] = spines[1];
    if (spine_count > 2 && b.nodes[UPPER_CHEST] < 0) b.nodes[UPPER_CHEST] = spines[spine_count - 1];
    const int hips = b.nodes[HIPS], left = b.nodes[UPPER_LEG], right = b.nodes[right_of(UPPER_LEG)];
    b.is_body = hips >= 0 && left >= 0 && right >= 0 && b.nodes[UPPER_ARM] >= 0 && b.nodes[right_of(UPPER_ARM)] >= 0;
    if (b.is_body) {
        const Vec up = v3(0, 1, 0);
        Vec side = plus(spot(&s->nodes[left].world), spot(&s->nodes[right].world), -1);
        side = unit(plus(side, up, -side.y));
        if (length(side) > 0.5f) b.facing = from_axes(side, up, cross(side, up));
    }
    const int foot = b.nodes[FOOT] >= 0 ? b.nodes[FOOT] : b.nodes[LOWER_LEG];
    if (hips >= 0 && foot >= 0) b.tall = s->nodes[hips].world.m[7] - s->nodes[foot].world.m[7];
    if (!(b.tall > 1e-6f)) b.tall = 0;
    return b;
}

// The bone after one in an arm or leg, which says where it points.
static int next_role(int role) {
    const int side = role >= SIDES + EACH_SIDE ? EACH_SIDE : 0, own = role - side;
    if (own == UPPER_ARM || own == LOWER_ARM || own == UPPER_LEG || own == LOWER_LEG) return role + 1;
    if (own == HAND) return FINGERS + 6 + side;
    return -1;
}

// --- Following ----------------------------------------------------------------------------

typedef struct { int from, role; Turn align; } Match;
struct Follows {
    const Skeleton *to, *from;
    Match *matches;
    Turn *rests; // of the nodes of `from`
    Turn across; // from its room to this one
    float ratio;
    uint32_t count;
};

static float size_of(const Skeleton *s) {
    Vec low = v3(INFINITY, INFINITY, INFINITY), high = v3(-INFINITY, -INFINITY, -INFINITY);
    for (uint32_t i = 0; i < s->count; i++) {
        const Vec at = spot(&s->nodes[i].world);
        low = v3(fminf(low.x, at.x), fminf(low.y, at.y), fminf(low.z, at.z));
        high = v3(fmaxf(high.x, at.x), fmaxf(high.y, at.y), fmaxf(high.z, at.z));
    }
    return s->count ? length(plus(high, low, -1)) : 0;
}

static bool same_name(const char *a, const char *b) {
    a = own_name(a), b = own_name(b);
    while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) a++, b++;
    return !*a && !*b;
}

Follows *follows_make(const Skeleton *to, const Skeleton *from) {
    Follows *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    *f = (Follows){.to = to, .from = from, .matches = malloc((to->count + 1) * sizeof *f->matches), .rests = malloc((from->count + 1) * sizeof *f->rests), .across = NO_TURN, .ratio = 1};
    if (!f->matches || !f->rests) {
        follows_free(f);
        return NULL;
    }
    for (uint32_t i = 0; i < from->count; i++) f->rests[i] = turn_of_place(&from->nodes[i].world);
    const Body3 a = body_of(to), b = body_of(from);
    const bool bodies = a.is_body && b.is_body;
    if (bodies) f->across = turned(a.facing, back(b.facing));
    const float mine = size_of(to), theirs = size_of(from);
    f->ratio = bodies && a.tall > 0 && b.tall > 0 ? a.tall / b.tall : mine > 1e-9f && theirs > 1e-9f ? mine / theirs : 1;
    for (uint32_t i = 0; i < to->count; i++) {
        f->matches[i] = (Match){-1, -1, NO_TURN};
        for (int r = 0; bodies && r < ROLES; r++) if (a.nodes[r] == (int)i) f->matches[i].role = r;
        const int role = f->matches[i].role;
        if (role >= 0) f->matches[i].from = b.nodes[role];
        // The same name is the same bone, but not one that both have as something else.
        for (uint32_t k = 0; role < 0 && k < from->count && f->matches[i].from < 0; k++) if (same_name(to->nodes[i].name, from->nodes[k].name)) f->matches[i].from = (int)k;
        if (f->matches[i].from < 0) continue;
        f->count++;
        // Arms that hang down at rest here and are spread there have to begin from the same place.
        const int next = role >= 0 ? next_role(role) : -1;
        if (next < 0 || a.nodes[next] < 0 || b.nodes[next] < 0) continue;
        const Vec own = plus(spot(&to->nodes[a.nodes[next]].world), spot(&to->nodes[i].world), -1);
        const Vec other = plus(spot(&from->nodes[b.nodes[next]].world), spot(&from->nodes[b.nodes[role]].world), -1);
        f->matches[i].align = from_to(own, turn_vec(f->across, other));
    }
    return f;
}

void follows_free(Follows *f) {
    if (!f) return;
    free(f->matches);
    free(f->rests);
    free(f);
}
uint32_t follows_count(const Follows *f) { return f->count; }

void follows_pose(const Follows *f, const Sampled *clip, uint32_t frame, Place *worlds) {
    const Turn *turns = clip->turns + (size_t)frame * f->from->count;
    const Vec *places = clip->places + (size_t)frame * f->from->count;
    for (uint32_t k = 0; k < f->to->count; k++) {
        const uint32_t i = f->to->order[k];
        const Node *n = &f->to->nodes[i];
        const Match *m = &f->matches[i];
        const Place above = n->parent >= 0 ? place_then(&worlds[n->parent], &n->local) : n->local;
        worlds[i] = above;
        if (m->from < 0) continue;
        const Node *s = &f->from->nodes[m->from];
        const Turn by = turned(turned(f->across, turned(turned(turns[m->from], back(f->rests[m->from])), back(f->across))), m->align);
        // How far it went besides what the bones above it did.
        Vec went;
        if (m->role == HIPS) went = plus(places[m->from], spot(&s->world), -1);
        else if (s->parent >= 0) {
            const Turn up = turned(turns[s->parent], back(f->rests[s->parent]));
            const Vec there = plus(places[s->parent], turn_vec(up, plus(spot(&s->world), spot(&f->from->nodes[s->parent].world), -1)), 1);
            went = plus(places[m->from], there, -1);
        } else went = plus(places[m->from], spot(&s->world), -1);
        const Vec from = m->role == HIPS ? spot(&n->world) : spot(&above);
        worlds[i] = moved(&n->world, by, plus(from, turn_vec(f->across, went), f->ratio));
    }
}

// --- Unity --------------------------------------------------------------------------------

typedef struct { float time, value[4], in[4], out[4]; } Key;
typedef enum { IS_TURN, IS_ANGLES, IS_PLACE, IS_SIZE, IS_NUMBER } CurveKind;
typedef struct { CurveKind kind; char path[256], name[96]; Key *keys; uint32_t count; } Curve;
typedef struct { Curve *all; uint32_t count, room; bool failed, packed; } Curves;

static Curve *add_curve(Curves *c) {
    if (c->count == c->room) {
        Curve *more = realloc(c->all, (c->room + 64) * sizeof *more);
        if (!more) {
            c->failed = true;
            return NULL;
        }
        c->all = more;
        c->room += 64;
    }
    c->all[c->count] = (Curve){0};
    return &c->all[c->count++];
}

// A number, or up to four of them as {x: 1, y: 2, z: 3, w: 4}. Unity writes steps as endless slopes.
static void read_numbers(const char *text, const char *end, float *to) {
    static const char names[] = "xyzw";
    const char *open = memchr(text, '{', (size_t)(end - text));
    if (!open) {
        to[0] = strtof(text, NULL);
        return;
    }
    for (int i = 0; i < 4; i++) {
        for (const char *c = open; c + 2 < end; c++) {
            if (*c != names[i] || c[1] != ':') continue;
            to[i] = strtof(c + 2, NULL);
            break;
        }
    }
}

static void read_curves(const char *text, Curves *c, float *stop) {
    CurveKind kind = IS_NUMBER;
    bool inside = false;
    Curve *now = NULL;
    Key *key = NULL;
    uint32_t room = 0;
    for (const char *line = text; *line;) {
        const char *end = line + strcspn(line, "\r\n"), *word = line;
        while (word < end && (*word == ' ' || *word == '-')) word++;
        const size_t deep = (size_t)(word - line);
        const bool item = deep >= 2 && memchr(line, '-', deep) != NULL && line[2] == '-' && line[0] == ' ';
        const char *colon = memchr(word, ':', (size_t)(end - word));
        const size_t len = colon ? (size_t)(colon - word) : 0;
        #define IS(text) (len == sizeof text - 1 && memcmp(word, text, len) == 0)
        if (deep == 2 && !item && colon) {
            // The next setting of the clip.
            now = NULL;
            key = NULL;
            inside = true;
            if (IS("m_RotationCurves")) kind = IS_TURN;
            else if (IS("m_EulerCurves")) kind = IS_ANGLES;
            else if (IS("m_PositionCurves")) kind = IS_PLACE;
            else if (IS("m_ScaleCurves")) kind = IS_SIZE;
            else if (IS("m_FloatCurves")) kind = IS_NUMBER;
            else {
                if (IS("m_CompressedRotationCurves") && !memchr(colon, '[', (size_t)(end - colon))) c->packed = true;
                inside = false;
            }
        } else if (inside && item) {
            now = add_curve(c);
            key = NULL;
            room = 0;
            if (now) now->kind = kind;
        } else if (now && colon && IS("time")) {
            if (now->count == room) {
                Key *more = realloc(now->keys, (room ? room * 2 : 16) * sizeof *more);
                if (!more) {
                    c->failed = true;
                    return;
                }
                now->keys = more;
                room = room ? room * 2 : 16;
            }
            key = &now->keys[now->count++];
            *key = (Key){.time = strtof(colon + 1, NULL)};
        } else if (key && colon && IS("value")) read_numbers(colon + 1, end, key->value);
        else if (key && colon && IS("inSlope")) read_numbers(colon + 1, end, key->in);
        else if (key && colon && IS("outSlope")) read_numbers(colon + 1, end, key->out);
        else if (now && colon && (IS("path") || IS("attribute"))) {
            char *to = IS("path") ? now->path : now->name;
            const size_t most = IS("path") ? sizeof now->path : sizeof now->name;
            const char *from = colon + 1;
            while (from < end && *from == ' ') from++;
            snprintf(to, most, "%.*s", (int)(end - from), from);
            key = NULL;
        }
        if (colon && IS("m_StopTime")) *stop = strtof(colon + 1, NULL);
        #undef IS
        line = end + strspn(end, "\r\n");
    }
}

static void curve_at(const Curve *c, float time, int many, float *to) {
    if (c->count == 0) return;
    // The first key after it.
    uint32_t next = 0, end = c->count;
    while (next < end) {
        const uint32_t half = (next + end) / 2;
        if (c->keys[half].time <= time) next = half + 1; else end = half;
    }
    const Key *b = &c->keys[next < c->count ? next : c->count - 1], *a = &c->keys[next ? next - 1 : 0];
    const float gap = b->time - a->time, t = gap > 1e-9f ? (time - a->time) / gap : 0, t2 = t * t, t3 = t2 * t;
    for (int i = 0; i < many; i++) {
        if (gap <= 1e-9f || !isfinite(a->out[i]) || !isfinite(b->in[i])) to[i] = a->value[i];
        else to[i] = (2 * t3 - 3 * t2 + 1) * a->value[i] + (t3 - 2 * t2 + t) * gap * a->out[i] + (3 * t2 - 2 * t3) * b->value[i] + (t3 - t2) * gap * b->in[i];
    }
}

// Unity's x points the other way.
static Turn from_unity(const float *q) { return unit_turn((Turn){q[0], -q[1], -q[2], q[3]}); }

// Degrees around z, then x, then y, as Unity turns.
static Turn from_angles(const float *a) {
    const Turn x = around(v3(a[0] * DEGREE, 0, 0)), y = around(v3(0, a[1] * DEGREE, 0)), z = around(v3(0, 0, a[2] * DEGREE)), all = turned(y, turned(x, z));
    return from_unity((const float[4]){all.x, all.y, all.z, all.w});
}

// Moves the bones a clip names.
static void pose_named(const Skeleton *to, const Curves *c, const int *nodes, float time, Place *worlds) {
    for (uint32_t k = 0; k < to->count; k++) {
        const uint32_t i = to->order[k];
        const Node *n = &to->nodes[i];
        Place local = n->local;
        for (uint32_t q = 0; q < c->count; q++) {
            if (nodes[q] != (int)i) continue;
            const Curve *curve = &c->all[q];
            float v[4] = {0, 0, 0, 1};
            curve_at(curve, time, curve->kind == IS_TURN ? 4 : 3, v);
            const Vec sizes = v3(length(column(&local, 0)), length(column(&local, 1)), length(column(&local, 2)));
            if (curve->kind == IS_PLACE) {
                // Unity counts in metres, and a file may count in anything.
                const float metre = n->parent >= 0 ? length(column(&to->nodes[n->parent].world, 0)) : 1;
                const float k_ = metre > 1e-9f ? 1 / metre : 1;
                local.m[3] = -v[0] * k_, local.m[7] = v[1] * k_, local.m[11] = v[2] * k_;
                continue;
            }
            Turn by = turn_of_place(&local);
            Vec wide = sizes;
            if (curve->kind == IS_SIZE) wide = v3(v[0], v[1], v[2]);
            else by = curve->kind == IS_TURN ? from_unity(v) : from_angles(v);
            const Place plain = {{wide.x, 0, 0, 0, 0, wide.y, 0, 0, 0, 0, wide.z, 0}};
            local = moved(&plain, by, spot(&local));
        }
        worlds[i] = n->parent >= 0 ? place_then(&worlds[n->parent], &local) : local;
    }
}

// The muscles of a body: which bone each moves, around which way for the left side, how far it goes at -1 and 1 in degrees,
// and where it is in a body with its arms spread. The ways are those of a body that looks along z with its left at x.
typedef struct { const char *name; int role; signed char x, y, z; bool twists; float low, high, spread; } Muscle;
static const Muscle middle[] = {
    {"Spine Front-Back", SPINE, -1, 0, 0, false, 40, 40, 0}, {"Spine Left-Right", SPINE, 0, 0, 1, false, 40, 40, 0}, {"Spine Twist Left-Right", SPINE, 0, -1, 0, true, 40, 40, 0},
    {"Chest Front-Back", CHEST, -1, 0, 0, false, 40, 40, 0}, {"Chest Left-Right", CHEST, 0, 0, 1, false, 40, 40, 0}, {"Chest Twist Left-Right", CHEST, 0, -1, 0, true, 40, 40, 0},
    {"UpperChest Front-Back", UPPER_CHEST, -1, 0, 0, false, 20, 20, 0}, {"UpperChest Left-Right", UPPER_CHEST, 0, 0, 1, false, 20, 20, 0}, {"UpperChest Twist Left-Right", UPPER_CHEST, 0, -1, 0, true, 20, 20, 0},
    {"Neck Nod Down-Up", NECK, -1, 0, 0, false, 40, 40, 0}, {"Neck Tilt Left-Right", NECK, 0, 0, 1, false, 40, 40, 0}, {"Neck Turn Left-Right", NECK, 0, -1, 0, true, 40, 40, 0},
    {"Head Nod Down-Up", HEAD, -1, 0, 0, false, 40, 40, 0}, {"Head Tilt Left-Right", HEAD, 0, 0, 1, false, 40, 40, 0}, {"Head Turn Left-Right", HEAD, 0, -1, 0, true, 40, 40, 0},
};
// On the right the ways around y and z are the other way round.
static const Muscle sides[] = {
    {"Shoulder Down-Up", SHOULDER, 0, 0, 1, false, 15, 30, 0}, {"Shoulder Front-Back", SHOULDER, 0, 1, 0, false, 15, 15, 0},
    {"Arm Down-Up", UPPER_ARM, 0, 0, 1, false, 60, 100, 0.4f}, {"Arm Front-Back", UPPER_ARM, 0, 1, 0, false, 100, 100, 0.3f}, {"Arm Twist In-Out", UPPER_ARM, -1, 0, 0, true, 90, 90, 0},
    {"Forearm Stretch", LOWER_ARM, 0, 1, 0, false, 80, 80, 1}, {"Forearm Twist In-Out", LOWER_ARM, -1, 0, 0, true, 90, 90, 0},
    {"Hand Down-Up", HAND, 0, 0, 1, false, 80, 80, 0}, {"Hand In-Out", HAND, 0, 1, 0, false, 40, 40, 0},
    {"Upper Leg Front-Back", UPPER_LEG, 1, 0, 0, false, 90, 50, 0.6f}, {"Upper Leg In-Out", UPPER_LEG, 0, 0, 1, false, 60, 60, 0}, {"Upper Leg Twist In-Out", UPPER_LEG, 0, 1, 0, true, 60, 60, 0},
    {"Lower Leg Stretch", LOWER_LEG, -1, 0, 0, false, 80, 80, 1}, {"Lower Leg Twist In-Out", LOWER_LEG, 0, 1, 0, true, 90, 90, 0},
    {"Foot Up-Down", FOOT, 1, 0, 0, false, 50, 50, 0}, {"Foot Twist In-Out", FOOT, 0, 1, 0, true, 30, 30, 0}, {"Toes Up-Down", TOES, 1, 0, 0, false, 50, 50, 0},
};
static const Muscle hands[] = {
    {"Thumb.1 Stretched", FINGERS, 0, -1, 0, false, 20, 20, 0}, {"Thumb.Spread", FINGERS, 0, 0, 1, false, 25, 25, 0}, {"Thumb.2 Stretched", FINGERS + 1, 0, -1, 0, false, 40, 35, 0.6f}, {"Thumb.3 Stretched", FINGERS + 2, 0, -1, 0, false, 40, 35, 0.6f},
    {"Index.1 Stretched", FINGERS + 3, 0, 0, 1, false, 50, 50, 0.67f}, {"Index.Spread", FINGERS + 3, 0, -1, 0, false, 20, 20, 0}, {"Index.2 Stretched", FINGERS + 4, 0, 0, 1, false, 45, 45, 0.8f}, {"Index.3 Stretched", FINGERS + 5, 0, 0, 1, false, 45, 45, 0.8f},
    {"Middle.1 Stretched", FINGERS + 6, 0, 0, 1, false, 50, 50, 0.67f}, {"Middle.Spread", FINGERS + 6, 0, -1, 0, false, 7.5f, 7.5f, 0}, {"Middle.2 Stretched", FINGERS + 7, 0, 0, 1, false, 45, 45, 0.8f}, {"Middle.3 Stretched", FINGERS + 8, 0, 0, 1, false, 45, 45, 0.8f},
    {"Ring.1 Stretched", FINGERS + 9, 0, 0, 1, false, 50, 50, 0.67f}, {"Ring.Spread", FINGERS + 9, 0, 1, 0, false, 7.5f, 7.5f, 0}, {"Ring.2 Stretched", FINGERS + 10, 0, 0, 1, false, 45, 45, 0.8f}, {"Ring.3 Stretched", FINGERS + 11, 0, 0, 1, false, 45, 45, 0.8f},
    {"Little.1 Stretched", FINGERS + 12, 0, 0, 1, false, 50, 50, 0.67f}, {"Little.Spread", FINGERS + 12, 0, 1, 0, false, 20, 20, 0}, {"Little.2 Stretched", FINGERS + 13, 0, 0, 1, false, 45, 45, 0.8f}, {"Little.3 Stretched", FINGERS + 14, 0, 0, 1, false, 45, 45, 0.8f},
};
enum { MUSCLES = sizeof middle / sizeof *middle + 2 * (sizeof sides / sizeof *sides + sizeof hands / sizeof *hands) };

typedef struct { Muscle muscle; const Curve *curve; } Pull;
typedef struct { Pull pulls[MUSCLES]; int count; const Curve *root_place[3], *root_turn[4]; bool any; } Human;

static const Curve *number_named(const Curves *c, const char *name) {
    for (uint32_t i = 0; i < c->count; i++) if (c->all[i].kind == IS_NUMBER && !*c->all[i].path && strcmp(c->all[i].name, name) == 0) return &c->all[i];
    return NULL;
}

static void add_pull(Human *h, const Curves *c, Muscle m, const char *before, bool right) {
    char name[128];
    snprintf(name, sizeof name, "%s%s", before, m.name);
    if (right) {
        m.role = right_of(m.role);
        m.y = (signed char)-m.y;
        m.z = (signed char)-m.z;
    }
    h->pulls[h->count] = (Pull){m, number_named(c, name)};
    h->any |= h->pulls[h->count++].curve != NULL;
}

static Human human_of(const Curves *c) {
    Human h = {0};
    for (size_t i = 0; i < sizeof middle / sizeof *middle; i++) add_pull(&h, c, middle[i], "", false);
    for (int right = 0; right < 2; right++) {
        for (size_t i = 0; i < sizeof sides / sizeof *sides; i++) add_pull(&h, c, sides[i], right ? "Right " : "Left ", right);
        for (size_t i = 0; i < sizeof hands / sizeof *hands; i++) add_pull(&h, c, hands[i], right ? "RightHand." : "LeftHand.", right);
    }
    static const char *const places[] = {"RootT.x", "RootT.y", "RootT.z"}, *const turns[] = {"RootQ.x", "RootQ.y", "RootQ.z", "RootQ.w"};
    for (int i = 0; i < 3; i++) h.any |= (h.root_place[i] = number_named(c, places[i])) != NULL;
    for (int i = 0; i < 4; i++) h.any |= (h.root_turn[i] = number_named(c, turns[i])) != NULL;
    return h;
}

// The bone a bone hangs on.
static int role_above(int role) {
    static const int own_sides[] = {[SHOULDER - SIDES] = UPPER_CHEST, [UPPER_ARM - SIDES] = SHOULDER, [LOWER_ARM - SIDES] = UPPER_ARM, [HAND - SIDES] = LOWER_ARM, [UPPER_LEG - SIDES] = HIPS, [LOWER_LEG - SIDES] = UPPER_LEG, [FOOT - SIDES] = LOWER_LEG, [TOES - SIDES] = FOOT};
    if (role == HIPS) return -1;
    if (role == NECK) return UPPER_CHEST;
    if (role < SIDES) return role - 1;
    const int side = role >= SIDES + EACH_SIDE ? EACH_SIDE : 0, own = role - side;
    const int above = own >= FINGERS ? ((own - FINGERS) % 3 ? own - 1 : HAND) : own_sides[own - SIDES];
    return above >= SIDES ? above + side : above;
}

// How much of the weight of a body is at a bone, in hundredths.
static float weight_at(int role) {
    if (role >= SIDES + EACH_SIDE) role -= EACH_SIDE;
    switch (role) {
        case HIPS: return 12; case SPINE: return 10; case CHEST: return 12; case UPPER_CHEST: return 12; case NECK: return 2; case HEAD: return 6;
        case UPPER_ARM: return 2.5f; case LOWER_ARM: return 2; case HAND: return 0.8f; case UPPER_LEG: return 10; case LOWER_LEG: return 5; case FOOT: return 1.5f;
        default: return 0;
    }
}

// A body with its arms spread and its legs straight, in its own directions, whatever the file has it in at rest.
typedef struct { Vec offsets[ROLES]; Turn aligns[ROLES]; bool there[ROLES]; float center; } Spread;

static Vec at_role(const Skeleton *s, const Body3 *b, int role) { return turn_vec(back(b->facing), spot(&s->nodes[b->nodes[role]].world)); }

static void lay_out(const Spread *s, const Turn *turns, Vec *at) {
    for (int r = 0; r < ROLES; r++) {
        // Those above have smaller numbers, on both sides.
        const int above = role_above(r);
        at[r] = above < 0 ? v3(0, 0, 0) : plus(at[above], turn_vec(turns[above], s->offsets[r]), 1);
    }
}
static Vec center_of(const Spread *s, const Vec *at) {
    Vec sum = v3(0, 0, 0);
    float all = 0;
    for (int r = 0; r < ROLES; r++) if (s->there[r]) sum = plus(sum, at[r], weight_at(r)), all += weight_at(r);
    return all > 0 ? v3(sum.x / all, sum.y / all, sum.z / all) : sum;
}
// Which way a body looks as a whole, from its hips and shoulders.
static Turn whole_turn(const Vec *at) {
    const Vec l = at[UPPER_LEG], r = at[right_of(UPPER_LEG)], a = at[UPPER_ARM], b = at[right_of(UPPER_ARM)];
    const Vec up = unit(plus(plus(a, b, 1), plus(l, r, 1), -1)), side = plus(plus(l, r, -1), plus(a, b, -1), 1), ahead = unit(cross(side, up));
    return length(up) > 0.5f && length(ahead) > 0.5f ? from_axes(cross(up, ahead), up, ahead) : NO_TURN;
}

static Spread spread_of(const Skeleton *s, const Body3 *b) {
    Spread out = {0};
    for (int r = 0; r < ROLES; r++) {
        out.aligns[r] = NO_TURN;
        out.there[r] = b->nodes[r] >= 0;
    }
    for (int side = 0; side < 2; side++) {
        const int d = side * EACH_SIDE;
        const Vec out_ = v3(side ? -1 : 1, 0, 0), down = v3(0, -1, 0);
        for (int r = SIDES; r < SIDES + EACH_SIDE; r++) {
            const int next = next_role(r + d);
            if (!out.there[r + d]) continue;
            // Fingers and toes go on as the hand and foot do.
            if (next >= 0 && out.there[next]) out.aligns[r + d] = from_to(plus(at_role(s, b, next), at_role(s, b, r + d), -1), r == UPPER_LEG || r == LOWER_LEG ? down : out_);
            else if (r == HAND || r >= FINGERS) out.aligns[r + d] = out.aligns[role_above(r + d)];
        }
    }
    for (int r = 1; r < ROLES; r++) {
        if (!out.there[r]) continue;
        // To the next bone above that is there; those between are at the same place.
        int above = role_above(r);
        while (above > HIPS && !out.there[above]) above = role_above(above);
        out.offsets[r] = turn_vec(out.aligns[above], plus(at_role(s, b, r), at_role(s, b, above), -1));
    }
    Turn still[ROLES];
    Vec at[ROLES];
    for (int r = 0; r < ROLES; r++) still[r] = NO_TURN;
    lay_out(&out, still, at);
    float low = 0;
    for (int r = 0; r < ROLES; r++) low = fminf(low, at[r].y);
    out.center = center_of(&out, at).y - low;
    return out;
}

static void pose_human(const Skeleton *to, const Body3 *b, const Spread *s, const Human *h, float time, Place *worlds) {
    Vec bends[ROLES] = {0}, twists[ROLES] = {0}, spread_bends[ROLES] = {0};
    for (int i = 0; i < h->count; i++) {
        const Muscle *m = &h->pulls[i].muscle;
        float value = 0;
        if (h->pulls[i].curve) curve_at(h->pulls[i].curve, time, 1, &value);
        const Vec way = v3(m->x, m->y, m->z);
        Vec *into = m->twists ? twists : bends;
        into[m->role] = plus(into[m->role], way, value * (value < 0 ? m->low : m->high) * DEGREE);
        spread_bends[m->role] = plus(spread_bends[m->role], way, m->spread * m->high * DEGREE);
    }
    Turn turns[ROLES];
    Vec at[ROLES];
    turns[HIPS] = NO_TURN;
    for (int r = 1; r < ROLES; r++) turns[r] = turned(turns[role_above(r)], turned(back(around(spread_bends[r])), turned(around(bends[r]), around(twists[r]))));
    lay_out(s, turns, at);
    // A clip says how the body as a whole is turned and where its weight is, and the hips follow from that.
    float q[4] = {0, 0, 0, 1}, p[3] = {0, 1, 0};
    for (int i = 0; i < 4; i++) if (h->root_turn[i]) curve_at(h->root_turn[i], time, 1, &q[i]);
    for (int i = 0; i < 3; i++) if (h->root_place[i]) curve_at(h->root_place[i], time, 1, &p[i]);
    const Turn whole = turned(from_unity(q), back(whole_turn(at)));
    const Vec center = turn_vec(whole, center_of(s, at)), rest = spot(&to->nodes[b->nodes[HIPS]].world);
    float low = 0;
    for (int r = 0; r < ROLES; r++) if (s->there[r]) low = fminf(low, at_role(to, b, r).y - at_role(to, b, HIPS).y);
    Vec hips = plus(v3(-p[0] * s->center, p[1] * s->center, p[2] * s->center), center, -1);
    hips = turn_vec(b->facing, hips);
    hips = v3(rest.x + hips.x, rest.y + low + hips.y, rest.z + hips.z);

    Turn by[ROLES];
    for (int r = 0; r < ROLES; r++) by[r] = turned(b->facing, turned(turned(turned(whole, turns[r]), s->aligns[r]), back(b->facing)));
    for (uint32_t k = 0; k < to->count; k++) {
        const uint32_t i = to->order[k];
        const Node *n = &to->nodes[i];
        worlds[i] = n->parent >= 0 ? place_then(&worlds[n->parent], &n->local) : n->local;
        for (int r = 0; r < ROLES; r++) if (b->nodes[r] == (int)i) worlds[i] = moved(&n->world, by[r], r == HIPS ? hips : spot(&worlds[i]));
    }
}

bool unity_read(const Skeleton *to, const char *text, const char *name, float most_seconds, UnityClip *clip, char *why, size_t cap) {
    *clip = (UnityClip){0};
    if (strncmp(text, "%YAML", 5) != 0) {
        snprintf(why, cap, "%s is not saved as text; in Unity set Asset Serialization to Force Text and save it again", name);
        return false;
    }
    Curves c = {0};
    float stop = 0;
    read_curves(text, &c, &stop);
    float last = 0;
    for (uint32_t i = 0; i < c.count; i++) if (c.all[i].count) last = fmaxf(last, c.all[i].keys[c.all[i].count - 1].time);
    int *nodes = malloc((c.count + 1) * sizeof *nodes);
    uint32_t named = 0;
    for (uint32_t i = 0; nodes && i < c.count; i++) {
        nodes[i] = -1;
        if (c.all[i].kind == IS_NUMBER || !*c.all[i].path) continue;
        for (uint32_t k = 0; k < to->count && nodes[i] < 0; k++) if (same_name(c.all[i].path, to->nodes[k].name)) nodes[i] = (int)k;
        named += nodes[i] >= 0;
    }
    const Human h = human_of(&c);
    const Body3 b = body_of(to);
    bool ok = false;
    if (!nodes || c.failed) snprintf(why, cap, "not enough memory for %s", name);
    else if (h.any && !b.is_body) snprintf(why, cap, "%s is for a body, and this model has no hips, arms and legs Livebeat knows", name);
    else if (!h.any && named == 0) snprintf(why, cap, c.packed ? "%s is compressed; switch Compression off in Unity" : c.count ? "%s moves no bone this model has" : "%s has no movement of bones", name);
    else {
        // A pose is a movement of one moment.
        clip->seconds = fminf(fmaxf(stop > 0 ? stop : last, 0.05f), most_seconds);
        clip->frames = (uint32_t)ceilf(clip->seconds * FRAMES_A_SECOND) + 1;
        snprintf(clip->name, sizeof clip->name, "%s", name);
        char *end = strrchr(clip->name, '.');
        if (end) *end = 0;
        clip->worlds = malloc((size_t)clip->frames * (to->count + 1) * sizeof *clip->worlds);
        ok = clip->worlds != NULL;
        if (!ok) snprintf(why, cap, "not enough memory for %s", name);
        const Spread s = h.any ? spread_of(to, &b) : (Spread){0};
        for (uint32_t f = 0; ok && f < clip->frames; f++) {
            const float time = clip->seconds * (float)f / (float)(clip->frames - 1);
            Place *worlds = clip->worlds + (size_t)f * to->count;
            if (h.any) pose_human(to, &b, &s, &h, time, worlds); else pose_named(to, &c, nodes, time, worlds);
        }
    }
    for (uint32_t i = 0; i < c.count; i++) free(c.all[i].keys);
    free(c.all);
    free(nodes);
    return ok;
}
