// The bodies 3D nodes show: a few made here, and models read from obj, stl and ply files here and others in ../model.c. The twin of ../mac/mesh.m,
// which leaves reading files to Model I/O.
#include "win.h"

#include <math.h>
#include <stdio.h>

enum { CUBE, BALL, RING, PYRAMID, GEM, CARD, FLOOR, MADE_HERE, ONCE = MADE_HERE + MORE_SHAPES, MADE = 2 * ONCE /* the same again in small triangles */, MOST_TRIANGLES = 600000, MOST_NEIGHBOURS = 256 };
static const float SAME_PLANE = 0.9976f; // cosine of 4 degrees: a line between flatter neighbours is no edge
static const float CREASE = 0.6f; // faces that turn more than this cosine stay apart in the light
static const float PI = 3.14159265f;

static struct {
    SRWLOCK lock;
    Body *all[VIZ_MESHES];
    wchar_t *paths[VIZ_MESHES];
} bodies = {.lock = SRWLOCK_INIT};

typedef struct { float x, y, z; } V3;
static V3 v3(float x, float y, float z) { return (V3){x, y, z}; }
static V3 add(V3 a, V3 b) { return v3(a.x + b.x, a.y + b.y, a.z + b.z); }
static V3 sub(V3 a, V3 b) { return v3(a.x - b.x, a.y - b.y, a.z - b.z); }
static V3 times(V3 a, float k) { return v3(a.x * k, a.y * k, a.z * k); }
static float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static V3 cross(V3 a, V3 b) { return v3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
static V3 unit(V3 a) {
    const float len = sqrtf(dot(a, a));
    return len > 0 ? times(a, 1 / len) : a;
}

// A list of anything that grows.
typedef struct { void *data; size_t count, room; bool failed; } List;
static void *more(List *l, size_t size) {
    if (l->count == l->room) {
        const size_t room = l->room ? l->room * 2 : 256;
        void *data = l->failed ? NULL : realloc(l->data, room * size);
        if (!data) {
            l->failed = true;
            return NULL;
        }
        l->data = data;
        l->room = room;
    }
    return (char *)l->data + size * l->count++;
}
static V3 *at_of(const VizCorner *c) { return (V3 *)c->at; }

// --- Making -------------------------------------------------------------------------------

static void add_corner(List *to, V3 at, V3 normal, float u, float v) {
    VizCorner *c = more(to, sizeof *c);
    if (c) *c = (VizCorner){{at.x, at.y, at.z}, {normal.x, normal.y, normal.z}, {u, v}, 7};
}

typedef V3 (*Surface)(float u, float v, V3 *normal);

// A surface over the unit square as `across` by `down` tiles. The picture on it repeats `repeats` times around.
static void add_surface(List *to, int across, int down, float repeats, Surface surface) {
    static const int order[6][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1}};
    for (int y = 0; y < down; y++) {
        for (int x = 0; x < across; x++) {
            for (int k = 0; k < 6; k++) {
                float u = (float)(x + order[k][0]) / across, v = (float)(y + order[k][1]) / down;
                V3 normal, at = surface(u, v, &normal);
                add_corner(to, at, normal, u * repeats, v);
            }
        }
    }
}

// A flat face with as much of a wide picture on it as fits its shape.
static void add_face(List *to, const V3 *at, int count) {
    V3 normal = unit(cross(sub(at[1], at[0]), sub(at[2], at[0]))), middle = {0};
    for (int i = 0; i < count; i++) middle = add(middle, times(at[i], 1.0f / count));
    if (dot(normal, middle) < 0) normal = times(normal, -1);
    V3 up = fabsf(normal.y) > 0.9f ? v3(0, 0, normal.y > 0 ? -1 : 1) : v3(0, 1, 0);
    V3 right = unit(cross(up, normal));
    up = cross(normal, right);
    float reach = 0;
    for (int i = 0; i < count; i++) reach = MAX(reach, MAX(fabsf(dot(sub(at[i], middle), right)), fabsf(dot(sub(at[i], middle), up))));
    for (int i = 2; i < count; i++) {
        const V3 three[3] = {at[0], at[i - 1], at[i]};
        for (int k = 0; k < 3; k++) {
            V3 d = times(sub(three[k], middle), 1 / reach);
            add_corner(to, three[k], normal, 0.5f + 0.5f * dot(d, right) * 9 / 16, 0.5f - 0.5f * dot(d, up));
        }
    }
}

static V3 ball(float u, float v, V3 *normal) {
    float a = (u - 0.25f) * 2 * PI, b = v * PI; // the middle of a picture in front
    return *normal = v3(sinf(b) * sinf(a), cosf(b), sinf(b) * cosf(a));
}
static V3 ring(float u, float v, V3 *normal) {
    float a = (0.25f - u + 1.0f / 6) * 2 * PI, b = (v - 0.25f) * 2 * PI; // one at the top, facing the front
    *normal = v3(cosf(b) * cosf(a), cosf(b) * sinf(a), sinf(b));
    return add(times(v3(cosf(a), sinf(a), 0), 0.72f), times(*normal, 0.28f));
}
static V3 card(float u, float v, V3 *normal) {
    *normal = v3(0, 0, 1);
    return v3(u * 2 - 1, (1 - v * 2) * 9 / 16, 0);
}

static V3 ground(float u, float v, V3 *normal) {
    *normal = v3(0, 1, 0);
    return v3((u * 2 - 1) * 5, 0, (v * 2 - 1) * 5);
}

static void make_body(List *to, uint32_t which) {
    switch (which) {
        case CUBE:
            for (int axis = 0; axis < 3; axis++) {
                for (int side = -1; side <= 1; side += 2) {
                    const float s = 0.75f;
                    float at[4][3];
                    for (int i = 0; i < 4; i++) {
                        at[i][axis] = side * s;
                        at[i][(axis + 1) % 3] = (i == 1 || i == 2) ? s : -s;
                        at[i][(axis + 2) % 3] = i >= 2 ? s : -s;
                    }
                    add_face(to, (const V3 *)at, 4);
                }
            }
            break;
        case BALL: add_surface(to, 32, 16, 2, ball); break;
        case RING: add_surface(to, 40, 16, 3, ring); break;
        case PYRAMID: {
            const float s = 0.8f, low = -0.55f;
            const V3 base[4] = {{-s, low, -s}, {s, low, -s}, {s, low, s}, {-s, low, s}}, top = {0, 0.85f, 0};
            add_face(to, base, 4);
            for (int i = 0; i < 4; i++) add_face(to, (V3[3]){base[i], base[(i + 1) % 4], top}, 3);
            break;
        }
        case GEM: {
            const float g = 1.618034f;
            const V3 p[12] = {{-1, g, 0}, {1, g, 0}, {-1, -g, 0}, {1, -g, 0}, {0, -1, g}, {0, 1, g}, {0, -1, -g}, {0, 1, -g}, {g, 0, -1}, {g, 0, 1}, {-g, 0, -1}, {-g, 0, 1}};
            static const int faces[20][3] = {{0, 11, 5}, {0, 5, 1}, {0, 1, 7}, {0, 7, 10}, {0, 10, 11}, {1, 5, 9}, {5, 11, 4}, {11, 10, 2}, {10, 7, 6}, {7, 1, 8},
                                             {3, 9, 4}, {3, 4, 2}, {3, 2, 6}, {3, 6, 8}, {3, 8, 9}, {4, 9, 5}, {2, 4, 11}, {6, 2, 10}, {8, 6, 7}, {9, 8, 1}};
            for (int i = 0; i < 20; i++) add_face(to, (V3[3]){unit(p[faces[i][0]]), unit(p[faces[i][1]]), unit(p[faces[i][2]])}, 3);
            break;
        }
        case FLOOR: add_surface(to, 10, 10, 1, ground); break;
        default: add_surface(to, 1, 1, 1, card); break;
    }
}

// --- Edges and normals --------------------------------------------------------------------

typedef struct { uint64_t key; uint32_t corner; float normal[3]; } Side;

static int by_key(const void *a, const void *b) {
    uint64_t x = ((const Side *)a)->key, y = ((const Side *)b)->key;
    return x < y ? -1 : x > y;
}

static uint64_t mixed(uint64_t v) {
    v = (v ^ v >> 33) * 0xff51afd7ed558ccdu;
    v = (v ^ v >> 33) * 0xc4ceb9fe1a85ec53u;
    return v ^ v >> 33;
}

// Mixed well, as the two ends of a side are added up and bodies are full of symmetry.
static uint64_t spot(const float *at) {
    uint64_t hash = 0;
    for (int k = 0; k < 3; k++) hash = mixed(hash + 0x9e3779b97f4a7c15u + (uint64_t)(int64_t)lroundf(at[k] * 8192));
    return hash;
}

// Twice as long as the triangle is large.
static V3 across(const VizCorner *three) { return cross(sub(*at_of(&three[1]), *at_of(&three[0])), sub(*at_of(&three[2]), *at_of(&three[0]))); }

// Leaves a line only where two faces really meet, so a square shows no diagonal.
static bool find_edges(VizCorner *corners, uint32_t count) {
    Side *sides = calloc(count, sizeof *sides);
    if (!sides) return false;
    for (uint32_t t = 0; t + 2 < count; t += 3) {
        uint64_t at[3];
        for (int k = 0; k < 3; k++) at[k] = spot(corners[t + k].at);
        const V3 normal = unit(across(&corners[t]));
        // Side k lies across from corner k.
        for (uint32_t k = 0; k < 3; k++) sides[t + k] = (Side){at[(k + 1) % 3] + at[(k + 2) % 3], t + k, {normal.x, normal.y, normal.z}};
    }
    qsort(sides, count, sizeof *sides, by_key);
    for (uint32_t i = 0; i < count;) {
        uint32_t end = i + 1;
        bool edge = true;
        while (end < count && sides[end].key == sides[i].key) {
            // The two may be wound either way round.
            float turn = fabsf(sides[i].normal[0] * sides[end].normal[0] + sides[i].normal[1] * sides[end].normal[1] + sides[i].normal[2] * sides[end].normal[2]);
            if (turn > SAME_PLANE) edge = false;
            end++;
        }
        if (!edge) {
            for (uint32_t k = i; k < end; k++) {
                uint32_t first = sides[k].corner / 3 * 3, bit = 1u << sides[k].corner % 3;
                for (int c = 0; c < 3; c++) corners[first + c].edges &= ~bit;
            }
        }
        i = end;
    }
    free(sides);
    return true;
}

// Gives corners without a normal one: smooth over faces that lie nearly the same way, sharp over the others.
static bool find_normals(VizCorner *corners, uint32_t count) {
    Side *spots = calloc(count, sizeof *spots); // the corners by place, each with its face
    if (!spots) return false;
    for (uint32_t t = 0; t + 2 < count; t += 3) {
        const V3 face = across(&corners[t]);
        for (uint32_t k = 0; k < 3; k++) spots[t + k] = (Side){spot(corners[t + k].at), t + k, {face.x, face.y, face.z}};
    }
    qsort(spots, count, sizeof *spots, by_key);
    for (uint32_t i = 0; i < count;) {
        uint32_t end = i + 1;
        while (end < count && spots[end].key == spots[i].key) end++;
        for (uint32_t k = i; k < end; k++) {
            VizCorner *c = &corners[spots[k].corner];
            if (c->normal[0] != 0 || c->normal[1] != 0 || c->normal[2] != 0) continue;
            const V3 own = *(V3 *)spots[k].normal, way = unit(own);
            V3 sum = own;
            // The tip of a cone with thousands of faces is no place to compare them all.
            if (end - i <= MOST_NEIGHBOURS) {
                for (uint32_t n = i; n < end; n++) {
                    const V3 other = *(V3 *)spots[n].normal;
                    if (n != k && dot(way, unit(other)) >= CREASE) sum = add(sum, other);
                }
            }
            sum = unit(sum);
            if (dot(sum, sum) == 0) sum = v3(0, 1, 0);
            memcpy(c->normal, &sum, sizeof sum);
        }
        i = end;
    }
    free(spots);
    return true;
}

// --- Files --------------------------------------------------------------------------------

static bool too_detailed(const List *to) { return to->count > (size_t)MOST_TRIANGLES * 3; }

typedef struct { V3 at, normal; float u, v; } Point;

// A face of any number of corners as triangles. Corners without a normal get one later.
static void add_polygon(List *to, const Point *first, const Point *before, const Point *last) {
    const Point *three[3] = {first, before, last};
    for (int k = 0; k < 3; k++) add_corner(to, three[k]->at, unit(three[k]->normal), three[k]->u, 1 - three[k]->v);
}

static const char *numbers(const char *at, float *out, int count) {
    for (int i = 0; i < count; i++) {
        while (*at == ' ' || *at == '\t') at++;
        char *end;
        const float value = strtof(at, &end);
        out[i] = end == at || !isfinite(value) ? 0 : value;
        at = end;
    }
    return at;
}

// An index as obj writes it: from 1, or back from the end.
static const float *entry(const List *l, long at, size_t size) {
    const long long place = at > 0 ? at - 1 : (long long)l->count + at;
    return at != 0 && place >= 0 && (size_t)place < l->count ? (const float *)((const char *)l->data + (size_t)place * size) : NULL;
}

static void read_obj(const char *text, List *to) {
    List places = {0}, pictures = {0}, normals = {0};
    for (const char *line = text; *line && !too_detailed(to);) {
        const char *next = line + strcspn(line, "\r\n");
        while (*line == ' ' || *line == '\t') line++;
        float *made;
        if (line[0] == 'v' && (line[1] == ' ' || line[1] == '\t')) { if ((made = more(&places, 12))) numbers(line + 1, made, 3); }
        else if (line[0] == 'v' && line[1] == 't') { if ((made = more(&pictures, 8))) numbers(line + 2, made, 2); }
        else if (line[0] == 'v' && line[1] == 'n') { if ((made = more(&normals, 12))) numbers(line + 2, made, 3); }
        else if (line[0] == 'f' && (line[1] == ' ' || line[1] == '\t')) {
            Point first = {0}, before = {0};
            int corners = 0;
            for (const char *at = line + 1; at < next;) {
                char *end;
                long which[3] = {strtol(at, &end, 10)}; // place, picture, normal
                if (end == at || end > next) break;
                for (int k = 1; k < 3 && *end == '/'; k++) which[k] = strtol(end + 1, &end, 10);
                at = end;
                while (*at == ' ' || *at == '\t') at++;
                Point p = {0};
                const float *place = entry(&places, which[0], 12), *picture = entry(&pictures, which[1], 8), *normal = entry(&normals, which[2], 12);
                if (!place) continue;
                p.at = *(const V3 *)place;
                if (picture) p.u = picture[0], p.v = picture[1];
                if (normal) p.normal = *(const V3 *)normal;
                if (corners == 0) first = p;
                if (corners >= 2) add_polygon(to, &first, &before, &p);
                before = p;
                corners++;
            }
        }
        line = next + strspn(next, "\r\n");
    }
    free(places.data);
    free(pictures.data);
    free(normals.data);
}

static void read_stl(const uint8_t *data, size_t len, List *to) {
    uint32_t count = 0;
    if (len >= 84) memcpy(&count, data + 80, 4);
    // Some of the other kind start with "solid" as well, so the length tells them apart.
    if (len >= 84 && len >= 84 + (uint64_t)count * 50 && count > 0) {
        for (uint32_t i = 0; i < count && !too_detailed(to); i++) {
            float f[12];
            memcpy(f, data + 84 + (size_t)i * 50, sizeof f);
            for (int k = 0; k < 12; k++) if (!isfinite(f[k])) f[k] = 0;
            for (int k = 1; k < 4; k++) add_corner(to, v3(f[k * 3], f[k * 3 + 1], f[k * 3 + 2]), (V3){0}, 0, 0);
        }
        return;
    }
    V3 three[3];
    int corners = 0;
    for (const char *at = (const char *)data; (at = strstr(at, "vertex")) && !too_detailed(to);) {
        at = numbers(at + 6, (float *)&three[corners++], 3);
        if (corners < 3) continue;
        for (int k = 0; k < 3; k++) add_corner(to, three[k], (V3){0}, 0, 0);
        corners = 0;
    }
}

// --- PLY ---

typedef enum { NO_TYPE, I8, U8, I16, U16, I32, U32, F32, F64 } Type;
typedef struct { Type type, counted; int meaning; } Property; // `counted` is the type of a list's length
typedef struct { const uint8_t *at, *end; bool text, big; } Reader;

static Type type_of(const char *word) {
    static const struct { const char *name; Type type; } known[] = {
        {"char", I8}, {"int8", I8}, {"uchar", U8}, {"uint8", U8}, {"short", I16}, {"int16", I16}, {"ushort", U16}, {"uint16", U16},
        {"int", I32}, {"int32", I32}, {"uint", U32}, {"uint32", U32}, {"float", F32}, {"float32", F32}, {"double", F64}, {"float64", F64}};
    for (size_t i = 0; i < COUNT(known); i++) if (strcmp(word, known[i].name) == 0) return known[i].type;
    return NO_TYPE;
}

static double read_value(Reader *r, Type type) {
    if (r->text) {
        char *end;
        const double value = strtod((const char *)r->at, &end);
        if ((const uint8_t *)end == r->at) r->at = r->end;
        else r->at = (const uint8_t *)end;
        return value;
    }
    static const uint8_t sizes[] = {0, 1, 1, 2, 2, 4, 4, 4, 8};
    const size_t size = sizes[type];
    uint8_t b[8] = {0};
    if ((size_t)(r->end - r->at) < size) {
        r->at = r->end;
        return 0;
    }
    for (size_t i = 0; i < size; i++) b[r->big ? size - 1 - i : i] = r->at[i];
    r->at += size;
    #define AS(kind) ({ kind value; memcpy(&value, b, sizeof value); (double)value; })
    switch (type) {
        case I8: return AS(int8_t);
        case U8: return AS(uint8_t);
        case I16: return AS(int16_t);
        case U16: return AS(uint16_t);
        case I32: return AS(int32_t);
        case U32: return AS(uint32_t);
        case F32: return AS(float);
        case F64: return AS(double);
        default: return 0;
    }
    #undef AS
}

static void read_ply(const char *data, size_t len, List *to) {
    enum { MOST = 64, CORNERS_OF_FACE = 8 };
    typedef struct { char name[32]; uint64_t count; Property properties[MOST]; int property_count; } Element;
    static const char *const meanings[] = {"x", "y", "z", "nx", "ny", "nz", "s", "t"};
    static const char *const others[] = {"", "", "", "", "", "", "u", "v"}, *const more_others[] = {"", "", "", "", "", "", "texture_u", "texture_v"};
    Element *elements = calloc(8, sizeof *elements);
    Point *points = NULL;
    uint64_t point_count = 0;
    int count = 0;
    Reader r = {.end = (const uint8_t *)data + len};
    bool ended = false;
    for (const char *line = data; elements && !ended && *line;) {
        const char *next = line + strcspn(line, "\n");
        char a[32] = {0}, b[32] = {0}, c[32] = {0}, d[32] = {0}, e[32] = {0}, copy[256] = {0};
        memcpy(copy, line, MIN((size_t)(next - line), sizeof copy - 1));
        sscanf_s(copy, "%31s %31s %31s %31s %31s", a, 32u, b, 32u, c, 32u, d, 32u, e, 32u);
        Element *now = count ? &elements[count - 1] : NULL;
        if (strcmp(a, "format") == 0) r.text = strcmp(b, "ascii") == 0, r.big = strcmp(b, "binary_big_endian") == 0;
        else if (strcmp(a, "element") == 0 && count < 8) {
            strcpy_s(elements[count].name, 32, b);
            elements[count++].count = strtoull(c, NULL, 10);
        } else if (strcmp(a, "property") == 0 && now && now->property_count < MOST) {
            const bool list = strcmp(b, "list") == 0;
            Property p = {.type = type_of(list ? d : b), .counted = list ? type_of(c) : NO_TYPE, .meaning = -1};
            const char *name = list ? e : c;
            for (int i = 0; i < 8 && !list; i++) if (strcmp(name, meanings[i]) == 0 || strcmp(name, others[i]) == 0 || strcmp(name, more_others[i]) == 0) p.meaning = i;
            if (list && (strcmp(name, "vertex_indices") == 0 || strcmp(name, "vertex_index") == 0)) p.meaning = CORNERS_OF_FACE;
            now->properties[now->property_count++] = p;
        } else if (strcmp(a, "end_header") == 0) ended = true;
        line = *next ? next + 1 : next;
        r.at = (const uint8_t *)line;
    }
    for (int i = 0; ended && i < count; i++) {
        const Element *el = &elements[i];
        const bool is_points = strcmp(el->name, "vertex") == 0;
        // No more than the file can hold, whatever it claims.
        if (is_points && el->count <= len && !points) points = calloc(el->count + 1, sizeof *points);
        for (uint64_t n = 0; n < el->count && r.at < r.end && !too_detailed(to); n++) {
            float values[8] = {0};
            for (int k = 0; k < el->property_count; k++) {
                const Property *p = &el->properties[k];
                if (!p->counted) {
                    const float value = (float)read_value(&r, p->type);
                    if (p->meaning >= 0) values[p->meaning] = isfinite(value) ? value : 0;
                    continue;
                }
                const double corners = read_value(&r, p->counted);
                const Point *first = NULL, *before = NULL;
                for (double c = 0; c < corners && r.at < r.end; c++) {
                    const double which = read_value(&r, p->type);
                    const Point *point = points && which >= 0 && which < (double)point_count ? &points[(uint64_t)which] : NULL;
                    if (p->meaning != CORNERS_OF_FACE || !point) continue;
                    if (!first) first = point;
                    else if (before) add_polygon(to, first, before, point);
                    if (first != point) before = point;
                }
            }
            if (is_points && points) points[point_count++] = (Point){{values[0], values[1], values[2]}, {values[3], values[4], values[5]}, values[6], values[7]};
        }
    }
    free(points);
    free(elements);
}

// The whole file with a zero behind it.
static char *read_file(const wchar_t *file, size_t *len) {
    HANDLE from = CreateFileW(file, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    LARGE_INTEGER size = {0};
    char *data = from != INVALID_HANDLE_VALUE && GetFileSizeEx(from, &size) && size.QuadPart < 1ll << 31 ? malloc((size_t)size.QuadPart + 1) : NULL;
    DWORD got = 0;
    if (data && (!ReadFile(from, data, (DWORD)size.QuadPart, &got, NULL) || got != size.QuadPart)) {
        free(data);
        data = NULL;
    }
    if (from != INVALID_HANDLE_VALUE) CloseHandle(from);
    if (data) data[got] = 0;
    *len = got;
    return data;
}

static bool read_model(const wchar_t *file, List *to) {
    const wchar_t *end = wcsrchr(file_name(file), L'.');
    enum { OBJ, STL, PLY, UNKNOWN } kind = !end ? UNKNOWN : _wcsicmp(end, L".obj") == 0 ? OBJ : _wcsicmp(end, L".stl") == 0 ? STL : _wcsicmp(end, L".ply") == 0 ? PLY : UNKNOWN;
    char *name = narrow(file_name(file));
    size_t len = 0;
    char *data = NULL;
    bool ok = false;
    if (GetFileAttributesW(file) == INVALID_FILE_ATTRIBUTES) viz_fail("there is no model at %s", name);
    else if (kind == UNKNOWN) viz_fail("%s is no model Livebeat can read on Windows; use fbx, gltf, glb, obj, stl or ply", name);
    else if (!(data = read_file(file, &len))) viz_fail("could not read %s", name);
    else {
        if (kind == OBJ) read_obj(data, to);
        else if (kind == STL) read_stl((const uint8_t *)data, len, to);
        else read_ply(data, len, to);
        VizCorner *corners = to->data;
        V3 low = {INFINITY, INFINITY, INFINITY}, high = {-INFINITY, -INFINITY, -INFINITY};
        for (size_t i = 0; i < to->count; i++) {
            const V3 at = *at_of(&corners[i]);
            low = v3(fminf(low.x, at.x), fminf(low.y, at.y), fminf(low.z, at.z));
            high = v3(fmaxf(high.x, at.x), fmaxf(high.y, at.y), fmaxf(high.z, at.z));
        }
        const float size = to->count ? sqrtf(dot(sub(high, low), sub(high, low))) * 0.5f : 0;
        if (to->failed) viz_fail("not enough memory for the model");
        else if (too_detailed(to)) viz_fail("%s is too detailed for a show: it has more than %d triangles", name, MOST_TRIANGLES);
        else if (to->count < 3 || !(size > 0) || !isfinite(size)) viz_fail("%s has nothing to show", name);
        else {
            // In the middle, and as large as the bodies made here.
            const V3 middle = times(add(low, high), 0.5f);
            for (size_t i = 0; i < to->count; i++) *at_of(&corners[i]) = times(sub(*at_of(&corners[i]), middle), 1 / size);
            ok = find_normals(corners, (uint32_t)to->count);
            if (!ok) viz_fail("not enough memory for the model");
        }
    }
    free(data);
    free(name);
    return ok;
}

// Puts the pictures of a model on the graphics card.
static bool keep_pictures(Body *b) {
    Model *m = b->model;
    if (!m) return true;
    b->textures = calloc(m->texture_count + 1, sizeof *b->textures);
    for (uint32_t i = 0; b->textures && i < m->texture_count; i++) {
        const ModelTexture *t = &m->textures[i];
        if (!picture_make(&b->textures[i], t->is_color ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM, t->width, t->height, WITH_MIPS, t->pixels, t->width * 4)) return false;
    }
    model_let_go_of_pixels(m);
    return b->textures;
}

// Takes over `path` and `model`.
static uint64_t keep(uint32_t place, List *data, wchar_t *path, Model *model) {
    const uint32_t bytes = (uint32_t)(data->count * sizeof(VizCorner));
    D3D11_BUFFER_DESC wanted = {.ByteWidth = bytes, .Usage = D3D11_USAGE_IMMUTABLE, .BindFlags = D3D11_BIND_SHADER_RESOURCE, .MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, .StructureByteStride = sizeof(VizCorner)};
    Body *made = calloc(1, sizeof *made);
    if (made) *made = (Body){.held = 1, .corners = (uint32_t)data->count, .model = model};
    const bool ok = made && win.device && !data->failed && data->count > 0 && find_edges(data->data, made->corners)
                 && SUCCEEDED(ID3D11Device_CreateBuffer(win.device, &wanted, &(D3D11_SUBRESOURCE_DATA){.pSysMem = data->data}, &made->buffer))
                 && SUCCEEDED(ID3D11Device_CreateShaderResourceView(win.device, (ID3D11Resource *)made->buffer, NULL, &made->view)) && keep_pictures(made);
    free(data->data);
    if (!ok) {
        if (made) body_drop(made); else model_free(model);
        free(path);
        viz_fail("not enough memory for the model");
        return UINT64_MAX;
    }
    AcquireSRWLockExclusive(&bodies.lock);
    bodies.all[place] = made;
    bodies.paths[place] = path;
    ReleaseSRWLockExclusive(&bodies.lock);
    return place;
}

uint64_t viz_body_make(uint32_t which) {
    if (which >= MADE) return UINT64_MAX;
    if (bodies.all[which]) return which;
    List made = {0};
    const uint32_t shape = which % ONCE;
    if (shape < MADE_HERE) make_body(&made, shape);
    else made.data = shape_make(shape - MADE_HERE, &made.count);
    if (which >= ONCE && made.data) made.data = corners_refine(made.data, &made.count, 0.11f, 60000);
    return keep(which, &made, NULL, NULL);
}

// The name a model is known by: its file, and those of its movements on lines below that. Takes over `file`.
static wchar_t *with_moves(wchar_t *file, const uint8_t *moves, size_t moves_len) {
    wchar_t *more = moves_len ? wide(moves, moves_len) : NULL;
    if (!more) return file;
    const size_t room = wcslen(file) + wcslen(more) + 2;
    wchar_t *both = malloc(room * sizeof *both);
    if (both) swprintf(both, room, L"%ls\n%ls", file, more);
    free(more);
    if (!both) return file;
    free(file);
    return both;
}

uint64_t viz_model_load(const uint8_t *path, size_t path_len, const uint8_t *moves, size_t moves_len) {
    if (path_len == 0) {
        viz_fail("no model chosen");
        return UINT64_MAX;
    }
    wchar_t *file = whole_path(path, path_len);
    if (!file) return UINT64_MAX;
    char *plain = narrow(file);
    const bool brings_more = plain && model_reads(plain);
    if (brings_more) file = with_moves(file, moves, moves_len);
    // Only the window thread loads, so a free place stays free until it is filled.
    uint32_t place = VIZ_MESHES;
    for (uint32_t i = VIZ_MESHES; i-- > MADE;) {
        if (bodies.paths[i] && _wcsicmp(bodies.paths[i], file) == 0) {
            free(plain);
            free(file);
            return i;
        }
        if (!bodies.paths[i]) place = i;
    }
    List data = {0};
    if (place < VIZ_MESHES && brings_more) {
        char *more = malloc(moves_len + 1);
        if (more) {
            memcpy(more, moves, moves_len);
            more[moves_len] = 0;
        }
        Model *model = model_read(plain, more, MOST_TRIANGLES);
        free(more);
        free(plain);
        if (!model) {
            free(file);
            return UINT64_MAX;
        }
        data = (List){.data = model->corners, .count = model->count};
        model->corners = NULL;
        return keep(place, &data, file, model);
    }
    free(plain);
    if (place == VIZ_MESHES) viz_fail("%d models are loaded already; remove one first", VIZ_MESHES - MADE);
    if (place == VIZ_MESHES || !read_model(file, &data)) {
        free(data.data);
        free(file);
        return UINT64_MAX;
    }
    return keep(place, &data, file, NULL);
}

uint64_t viz_words_load(const uint8_t *font, size_t font_len, uint32_t style, const uint8_t *words, size_t words_len, uint32_t fine) {
    // No file is called this, with a line break in its name.
    const size_t room = font_len + words_len + 32;
    char *key = malloc(room);
    if (!key) return UINT64_MAX;
    snprintf(key, room, "words%u\n%.*s\n%u\n%.*s", fine, (int)font_len, (const char *)font, style, (int)words_len, (const char *)words);
    wchar_t *name = wide((const uint8_t *)key, strlen(key));
    free(key);
    uint32_t place = VIZ_MESHES;
    for (uint32_t i = VIZ_MESHES; name && i-- > MADE;) {
        if (bodies.paths[i] && wcscmp(bodies.paths[i], name) == 0) {
            free(name);
            return i;
        }
        if (!bodies.paths[i]) place = i;
    }
    if (place == VIZ_MESHES) viz_fail("%d models are loaded already; remove one first", VIZ_MESHES - MADE);
    Model *model = name && place < VIZ_MESHES ? letters_make(font, font_len, style, words, words_len, fine) : NULL;
    if (!model) {
        free(name);
        return UINT64_MAX;
    }
    List data = {.data = model->corners, .count = model->count};
    model->corners = NULL;
    return keep(place, &data, name, model);
}

void viz_model_keep(uint64_t places) {
    AcquireSRWLockExclusive(&bodies.lock);
    for (int i = 0; i < VIZ_MESHES; i++) {
        if (places >> i & 1) continue;
        body_drop(bodies.all[i]); // a frame being drawn holds on to it itself
        bodies.all[i] = NULL;
        free(bodies.paths[i]);
        bodies.paths[i] = NULL;
    }
    ReleaseSRWLockExclusive(&bodies.lock);
}

uint64_t viz_model_about(uint64_t place, uint8_t *out, size_t cap) {
    Body *b = place < VIZ_MESHES ? body_hold((uint32_t)place) : NULL;
    const uint64_t len = b ? model_about(b->model, out, cap) : 0;
    body_drop(b);
    return len;
}

Body *body_hold(uint32_t place) {
    if (place >= VIZ_MESHES) return NULL;
    AcquireSRWLockShared(&bodies.lock);
    Body *b = bodies.all[place];
    if (b) InterlockedIncrement(&b->held);
    ReleaseSRWLockShared(&bodies.lock);
    return b;
}

void body_drop(Body *b) {
    if (!b || InterlockedDecrement(&b->held) > 0) return;
    for (uint32_t i = 0; b->textures && i < b->model->texture_count; i++) picture_free(&b->textures[i]);
    RELEASE(b->view);
    RELEASE(b->buffer);
    free(b->textures);
    model_free(b->model);
    free(b);
}
