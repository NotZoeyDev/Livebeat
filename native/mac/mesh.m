// The bodies 3D nodes show: a few made here, and models read from files by ../model.c or Model I/O.
#import "../viz.h"
#import "../model.h"

#import <ModelIO/ModelIO.h>
#import <os/lock.h>
#import <simd/simd.h>

enum { CUBE, BALL, RING, PYRAMID, GEM, CARD, FLOOR, MADE_HERE, ONCE = MADE_HERE + MORE_SHAPES, MADE = 2 * ONCE /* the same again in small triangles */, MOST_TRIANGLES = 600000 };
static const float SAME_PLANE = 0.9976f; // cosine of 4 degrees: a line between flatter neighbours is no edge

static struct {
    os_unfair_lock lock;
    VizBody *all[VIZ_MESHES];
    NSString *paths[VIZ_MESHES];
} bodies = {.lock = OS_UNFAIR_LOCK_INIT};

@implementation VizBody
- (void)dealloc {
    model_free(_model);
}
@end

// --- Making -------------------------------------------------------------------------------

static void add_corner(NSMutableData *to, simd_float3 at, simd_float3 normal, float u, float v) {
    VizCorner c = {{at.x, at.y, at.z}, {normal.x, normal.y, normal.z}, {u, v}, 7};
    [to appendBytes:&c length:sizeof c];
}

typedef simd_float3 (^Surface)(float u, float v, simd_float3 *normal);

// A surface over the unit square as `across` by `down` tiles. The picture on it repeats `times` around.
static void add_surface(NSMutableData *to, int across, int down, float times, Surface surface) {
    static const int order[6][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 0}, {1, 1}, {0, 1}};
    for (int y = 0; y < down; y++) {
        for (int x = 0; x < across; x++) {
            for (int k = 0; k < 6; k++) {
                float u = (float)(x + order[k][0]) / across, v = (float)(y + order[k][1]) / down;
                simd_float3 normal, at = surface(u, v, &normal);
                add_corner(to, at, normal, u * times, v);
            }
        }
    }
}

// A flat face with as much of a wide picture on it as fits its shape.
static void add_face(NSMutableData *to, const simd_float3 *at, int count) {
    simd_float3 normal = simd_normalize(simd_cross(at[1] - at[0], at[2] - at[0])), middle = {0, 0, 0};
    for (int i = 0; i < count; i++) middle += at[i] / count;
    if (simd_dot(normal, middle) < 0) normal = -normal;
    simd_float3 up = fabsf(normal.y) > 0.9f ? simd_make_float3(0, 0, normal.y > 0 ? -1 : 1) : simd_make_float3(0, 1, 0);
    simd_float3 right = simd_normalize(simd_cross(up, normal));
    up = simd_cross(normal, right);
    float reach = 0;
    for (int i = 0; i < count; i++) reach = MAX(reach, MAX(fabsf(simd_dot(at[i] - middle, right)), fabsf(simd_dot(at[i] - middle, up))));
    for (int i = 2; i < count; i++) {
        const simd_float3 three[3] = {at[0], at[i - 1], at[i]};
        for (int k = 0; k < 3; k++) {
            simd_float3 d = (three[k] - middle) / reach;
            add_corner(to, three[k], normal, 0.5f + 0.5f * simd_dot(d, right) * 9 / 16, 0.5f - 0.5f * simd_dot(d, up));
        }
    }
}

static NSMutableData *make_body(int which) {
    NSMutableData *to = [NSMutableData data];
    switch (which) {
        case CUBE: {
            const float s = 0.75f;
            for (int axis = 0; axis < 3; axis++) {
                for (int side = -1; side <= 1; side += 2) {
                    simd_float3 at[4];
                    for (int i = 0; i < 4; i++) {
                        at[i][axis] = side * s;
                        at[i][(axis + 1) % 3] = (i == 1 || i == 2) ? s : -s;
                        at[i][(axis + 2) % 3] = i >= 2 ? s : -s;
                    }
                    add_face(to, at, 4);
                }
            }
            break;
        }
        case BALL:
            add_surface(to, 32, 16, 2, ^(float u, float v, simd_float3 *normal) {
                float a = (u - 0.25f) * 2 * (float)M_PI, b = v * (float)M_PI; // the middle of a picture in front
                return *normal = simd_make_float3(sinf(b) * sinf(a), cosf(b), sinf(b) * cosf(a));
            });
            break;
        case RING:
            add_surface(to, 40, 16, 3, ^(float u, float v, simd_float3 *normal) {
                float a = (0.25f - u + 1.0f / 6) * 2 * (float)M_PI, b = (v - 0.25f) * 2 * (float)M_PI; // one at the top, facing the front
                *normal = simd_make_float3(cosf(b) * cosf(a), cosf(b) * sinf(a), sinf(b));
                return simd_make_float3(cosf(a), sinf(a), 0) * 0.72f + *normal * 0.28f;
            });
            break;
        case PYRAMID: {
            const float s = 0.8f, low = -0.55f;
            const simd_float3 base[4] = {{-s, low, -s}, {s, low, -s}, {s, low, s}, {-s, low, s}}, top = {0, 0.85f, 0};
            add_face(to, base, 4);
            for (int i = 0; i < 4; i++) add_face(to, (simd_float3[3]){base[i], base[(i + 1) % 4], top}, 3);
            break;
        }
        case GEM: {
            const float g = 1.618034f;
            const simd_float3 p[12] = {{-1, g, 0}, {1, g, 0}, {-1, -g, 0}, {1, -g, 0}, {0, -1, g}, {0, 1, g}, {0, -1, -g}, {0, 1, -g}, {g, 0, -1}, {g, 0, 1}, {-g, 0, -1}, {-g, 0, 1}};
            static const int faces[20][3] = {{0, 11, 5}, {0, 5, 1}, {0, 1, 7}, {0, 7, 10}, {0, 10, 11}, {1, 5, 9}, {5, 11, 4}, {11, 10, 2}, {10, 7, 6}, {7, 1, 8},
                                             {3, 9, 4}, {3, 4, 2}, {3, 2, 6}, {3, 6, 8}, {3, 8, 9}, {4, 9, 5}, {2, 4, 11}, {6, 2, 10}, {8, 6, 7}, {9, 8, 1}};
            for (int i = 0; i < 20; i++) add_face(to, (simd_float3[3]){simd_normalize(p[faces[i][0]]), simd_normalize(p[faces[i][1]]), simd_normalize(p[faces[i][2]])}, 3);
            break;
        }
        case FLOOR:
            add_surface(to, 10, 10, 1, ^(float u, float v, simd_float3 *normal) {
                *normal = simd_make_float3(0, 1, 0);
                return simd_make_float3((u * 2 - 1) * 5, 0, (v * 2 - 1) * 5);
            });
            break;
        default:
            add_surface(to, 1, 1, 1, ^(float u, float v, simd_float3 *normal) {
                *normal = simd_make_float3(0, 0, 1);
                return simd_make_float3(u * 2 - 1, (1 - v * 2) * 9 / 16, 0);
            });
            break;
    }
    return to;
}

// --- Edges --------------------------------------------------------------------------------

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

// Leaves a line only where two faces really meet, so a square shows no diagonal.
static void find_edges(NSMutableData *data) {
    VizCorner *corners = data.mutableBytes;
    uint32_t count = (uint32_t)(data.length / sizeof *corners);
    NSMutableData *room = [NSMutableData dataWithLength:count * sizeof(Side)];
    Side *sides = room.mutableBytes;
    for (uint32_t t = 0; t + 2 < count; t += 3) {
        simd_float3 p[3];
        uint64_t at[3];
        for (int k = 0; k < 3; k++) {
            p[k] = simd_make_float3(corners[t + k].at[0], corners[t + k].at[1], corners[t + k].at[2]);
            at[k] = spot(corners[t + k].at);
        }
        simd_float3 normal = simd_cross(p[1] - p[0], p[2] - p[0]);
        normal = simd_length(normal) > 0 ? simd_normalize(normal) : normal;
        // Side k lies across from corner k.
        for (int k = 0; k < 3; k++) sides[t + k] = (Side){at[(k + 1) % 3] + at[(k + 2) % 3], t + k, {normal.x, normal.y, normal.z}};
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
}

// --- Files --------------------------------------------------------------------------------

static NSMutableData *read_model(NSString *file) {
    if (![NSFileManager.defaultManager fileExistsAtPath:file]) {
        viz_fail("there is no model at %s", file.UTF8String);
        return nil;
    }
    if (![MDLAsset canImportFileExtension:file.pathExtension.lowercaseString]) {
        viz_fail("%s is no model macOS can read; use fbx, gltf, glb, obj, stl, ply, usdz or abc", file.lastPathComponent.UTF8String);
        return nil;
    }
    MDLVertexDescriptor *layout = [MDLVertexDescriptor new];
    layout.attributes[0] = [[MDLVertexAttribute alloc] initWithName:MDLVertexAttributePosition format:MDLVertexFormatFloat3 offset:0 bufferIndex:0];
    layout.attributes[1] = [[MDLVertexAttribute alloc] initWithName:MDLVertexAttributeNormal format:MDLVertexFormatFloat3 offset:12 bufferIndex:0];
    layout.attributes[2] = [[MDLVertexAttribute alloc] initWithName:MDLVertexAttributeTextureCoordinate format:MDLVertexFormatFloat2 offset:24 bufferIndex:0];
    layout.layouts[0] = [[MDLVertexBufferLayout alloc] initWithStride:32];

    MDLAsset *asset = [[MDLAsset alloc] initWithURL:[NSURL fileURLWithPath:file]];
    NSMutableData *to = [NSMutableData data];
    simd_float3 low = {INFINITY, INFINITY, INFINITY}, high = -low;
    for (MDLMesh *mesh in [asset childObjectsOfClass:MDLMesh.class]) {
        if (![mesh vertexAttributeDataForAttributeNamed:MDLVertexAttributeNormal]) [mesh addNormalsWithAttributeNamed:MDLVertexAttributeNormal creaseThreshold:0.6f];
        mesh.vertexDescriptor = layout;
        if (mesh.vertexBuffers.count == 0) continue;
        simd_float4x4 place = [MDLTransform globalTransformWithObject:mesh atTime:0];
        simd_float3x3 turn = {{place.columns[0].xyz, place.columns[1].xyz, place.columns[2].xyz}};
        NS_VALID_UNTIL_END_OF_SCOPE MDLMeshBufferMap *corners_map = mesh.vertexBuffers[0].map;
        const float *vertices = corners_map.bytes;
        for (MDLSubmesh *given in mesh.submeshes) {
            MDLSubmesh *part = given;
            if (part.geometryType != MDLGeometryTypeTriangles) part = [[MDLSubmesh alloc] initWithMDLSubmesh:given indexType:MDLIndexBitDepthUInt32 geometryType:MDLGeometryTypeTriangles];
            if (!part) continue;
            // Smaller indices come as a new buffer that nothing else holds on to.
            NS_VALID_UNTIL_END_OF_SCOPE id<MDLMeshBuffer> wide = [part indexBufferAsIndexType:MDLIndexBitDepthUInt32];
            NS_VALID_UNTIL_END_OF_SCOPE MDLMeshBufferMap *mapped = wide.map;
            const uint32_t *indices = mapped.bytes;
            if (to.length / sizeof(VizCorner) + part.indexCount > MOST_TRIANGLES * 3) {
                viz_fail("%s is too detailed for a show: it has more than %d triangles", file.lastPathComponent.UTF8String, MOST_TRIANGLES);
                return nil;
            }
            for (NSUInteger i = 0; i < part.indexCount / 3 * 3; i++) {
                if (indices[i] >= mesh.vertexCount) break;
                const float *v = vertices + indices[i] * 8;
                simd_float3 at = simd_mul(place, simd_make_float4(v[0], v[1], v[2], 1)).xyz, normal = simd_mul(turn, simd_make_float3(v[3], v[4], v[5]));
                low = simd_min(low, at), high = simd_max(high, at);
                add_corner(to, at, simd_length(normal) > 0 ? simd_normalize(normal) : simd_make_float3(0, 1, 0), v[6], 1 - v[7]);
            }
        }
    }
    float size = simd_length(high - low) * 0.5f;
    if (to.length < 3 * sizeof(VizCorner) || !(size > 0) || !isfinite(size)) {
        viz_fail("%s has nothing to show", file.lastPathComponent.UTF8String);
        return nil;
    }
    // In the middle, and as large as the bodies made here.
    simd_float3 middle = (low + high) * 0.5f;
    VizCorner *corners = to.mutableBytes;
    for (NSUInteger i = 0; i < to.length / sizeof *corners; i++) {
        for (int k = 0; k < 3; k++) corners[i].at[k] = (corners[i].at[k] - middle[k]) / size;
    }
    return to;
}

// Puts the pictures of a model where the GPU has them.
static NSArray<id<MTLTexture>> *keep_pictures(Model *m) {
    NSMutableArray *all = [NSMutableArray array];
    for (uint32_t i = 0; i < m->texture_count; i++) {
        const ModelTexture *t = &m->textures[i];
        id<MTLTexture> made = viz_make_texture(t->is_color ? MTLPixelFormatRGBA8Unorm_sRGB : MTLPixelFormatRGBA8Unorm, t->width, t->height, MTLStorageModeShared, true);
        if (!made) return nil;
        [made replaceRegion:MTLRegionMake2D(0, 0, t->width, t->height) mipmapLevel:0 withBytes:t->pixels bytesPerRow:t->width * 4];
        if (made.mipmapLevelCount > 1) viz_fill_mips(made);
        [all addObject:made];
    }
    model_let_go_of_pixels(m);
    return all;
}

// Takes over `model`.
// One of those every system makes the same way.
static NSMutableData *more_shape(int which) {
    size_t count = 0;
    VizCorner *corners = shape_make((uint32_t)which, &count);
    return corners ? [NSMutableData dataWithBytesNoCopy:corners length:count * sizeof(VizCorner) freeWhenDone:YES] : [NSMutableData data];
}

static NSMutableData *made_shape(uint32_t which) {
    const uint32_t shape = which % ONCE;
    NSMutableData *made = shape < MADE_HERE ? make_body((int)shape) : more_shape((int)shape - MADE_HERE);
    if (which < ONCE || made.length == 0) return made;
    VizCorner *corners = malloc(made.length);
    if (!corners) return made;
    memcpy(corners, made.bytes, made.length);
    size_t count = made.length / sizeof(VizCorner);
    corners = corners_refine(corners, &count, 0.11f, 60000);
    return [NSMutableData dataWithBytesNoCopy:corners length:count * sizeof(VizCorner) freeWhenDone:YES];
}

static uint64_t keep(int place, NSMutableData *data, NSString *path, Model *model) {
    find_edges(data);
    VizBody *made = [VizBody new];
    made.model = model;
    made.corners = [viz_device() newBufferWithBytes:data.bytes length:data.length options:MTLResourceStorageModeShared];
    if (model) made.textures = keep_pictures(model);
    if (!made.corners || (model && !made.textures)) {
        viz_fail("not enough memory for the model");
        return UINT64_MAX;
    }
    os_unfair_lock_lock(&bodies.lock);
    bodies.all[place] = made;
    bodies.paths[place] = path;
    os_unfair_lock_unlock(&bodies.lock);
    return (uint64_t)place;
}

uint64_t viz_body_make(uint32_t which) {
    @autoreleasepool {
        if (which >= MADE) return UINT64_MAX;
        return bodies.all[which] ? which : keep((int)which, made_shape(which), @"", NULL);
    }
}

uint64_t viz_model_load(const uint8_t *path, size_t path_len, const uint8_t *moves, size_t moves_len) {
    @autoreleasepool {
        NSString *file = viz_string(path, path_len).stringByExpandingTildeInPath;
        if (file.length == 0) {
            viz_fail("no model chosen");
            return UINT64_MAX;
        }
        // It is known by its file, and those of its movements on lines below that.
        const bool brings_more = model_reads(file.fileSystemRepresentation);
        NSString *more = brings_more && moves_len ? viz_string(moves, moves_len) : nil, *known = more ? [NSString stringWithFormat:@"%@\n%@", file, more] : file;
        // Only the window thread loads, so a free place stays free until it is filled.
        int place = -1;
        for (int i = VIZ_MESHES - 1; i >= MADE; i--) {
            if ([bodies.paths[i] isEqualToString:known]) return (uint64_t)i;
            if (!bodies.paths[i]) place = i;
        }
        if (place < 0) {
            viz_fail("%d models are loaded already; remove one first", VIZ_MESHES - MADE);
            return UINT64_MAX;
        }
        if (brings_more) {
            Model *model = model_read(file.fileSystemRepresentation, more.UTF8String, MOST_TRIANGLES);
            if (!model) return UINT64_MAX;
            NSMutableData *data = [NSMutableData dataWithBytesNoCopy:model->corners length:model->count * sizeof(VizCorner) freeWhenDone:YES];
            model->corners = NULL;
            return keep(place, data, known, model);
        }
        NSMutableData *data = read_model(file);
        return data ? keep(place, data, file, NULL) : UINT64_MAX;
    }
}

uint64_t viz_words_load(const uint8_t *font, size_t font_len, uint32_t style, const uint8_t *words, size_t words_len, uint32_t fine) {
    @autoreleasepool {
        // No file is called this, with a line break in its name.
        NSString *name = [NSString stringWithFormat:@"words%u\n%@\n%u\n%@", fine, viz_string(font, font_len), style, viz_string(words, words_len)];
        int place = -1;
        for (int i = VIZ_MESHES - 1; i >= MADE; i--) {
            if ([bodies.paths[i] isEqualToString:name]) return (uint64_t)i;
            if (!bodies.paths[i]) place = i;
        }
        if (place < 0) {
            viz_fail("%d models are loaded already; remove one first", VIZ_MESHES - MADE);
            return UINT64_MAX;
        }
        Model *model = letters_make(font, font_len, style, words, words_len, fine);
        if (!model) return UINT64_MAX;
        NSMutableData *data = [NSMutableData dataWithBytesNoCopy:model->corners length:model->count * sizeof(VizCorner) freeWhenDone:YES];
        model->corners = NULL;
        return keep(place, data, name, model);
    }
}

void viz_model_keep(uint64_t places) {
    os_unfair_lock_lock(&bodies.lock);
    for (int i = 0; i < VIZ_MESHES; i++) {
        if (places >> i & 1) continue;
        bodies.all[i] = nil;
        bodies.paths[i] = nil;
    }
    os_unfair_lock_unlock(&bodies.lock);
}

uint64_t viz_model_about(uint64_t place, uint8_t *out, size_t cap) {
    VizBody *body = place < VIZ_MESHES ? viz_body((uint32_t)place) : nil;
    return body ? model_about(body.model, out, cap) : 0;
}

VizBody *viz_body(uint32_t place) {
    if (place >= VIZ_MESHES) return nil;
    os_unfair_lock_lock(&bodies.lock);
    VizBody *body = bodies.all[place];
    os_unfair_lock_unlock(&bodies.lock);
    return body;
}
