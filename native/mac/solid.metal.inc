R"msl(
// --- 3D ---

// The twin of `VizCorner` in native/viz.h. Bit k of `edges` says whether the side across from corner k shows.
struct Corner {
    packed_float3 at, normal;
    packed_float2 uv;
    uint edges, bones, weights;
};
// The camera, then the air and the lamp of a room without any as the camera sees it, then where a body is, what it is
// made of, the way from the camera to the light with a shadow, and the lamps: four each, see `lit_by`.
struct ViewSettings {
    float to_x, to_y, to_z, orbit, tilt, roll, distance, lens;
    float fog, fog_from, lamp_x, lamp_y, lamp_z, aspect, parallel, ambient;
    float x, y, z, spin, tumble, lean, size, spread;
    float metal, rough, glow, clear, rim, made, phase, lamp_count;
    float4 shadow_x, shadow_y, shadow_z;
    float shadow_lens, shadow_parallel, shadow_lamp, shadow_far;
    float4 lamps[32];
};
// `pixel` in points. From `part` on it is what a model brings along: `ModelPart` in native/model.h.
struct SolidSettings {
    float hue, rainbow, colour, light, lines, look, copies, stagger, taken, pixel, arrange, posed;
    float part, part_metal, part_rough, cutoff, part_r, part_g, part_b, part_a, glow_r, glow_g, glow_b, pictures;
    float painted, picture, faces, part_shown, seen_orbit, seen_tilt, seen_roll, spare;
    // What a 3D deform does, see `shaped`, and what the body turns into.
    float twist, bend, taper, wave, wave_size, moved, noise, noise_size, inflate, explode, shrink, turn, blocky, jitter, melt, morph;
    float deformed, along, way, all_lines, own_tris, other_first, other_tris, other_bones;
    float wide, high, deep, spare_end; // a 3D picture: 1 in its own colours or 2 lit, and 1 for its solid part or 2 for the rest
};
enum Arrange : int { IN_RING, IN_BALL, IN_GRID, IN_SPIRAL, IN_CLOUD };
enum Look : int { SOLID_LOOK, LINES_LOOK, BOTH_LOOK };

constant float NEAR = 0.05, FAR = 200.0;

struct SolidVertex {
    float4 position [[position]];
    float3 normal, eye; // as the camera sees them
    float2 uv;
    float3 across; // from each side of its triangle, 0 on it
    float3 shows [[flat]];
    float hue [[flat]];
    float depth;
};

static float3 around_y(float3 p, float a) { return float3(p.x * cos(a) + p.z * sin(a), p.y, p.z * cos(a) - p.x * sin(a)); }
static float3 around_x(float3 p, float a) { return float3(p.x, p.y * cos(a) - p.z * sin(a), p.y * sin(a) + p.z * cos(a)); }
static float3 around_z(float3 p, float a) { return float3(p.x * cos(a) - p.y * sin(a), p.x * sin(a) + p.y * cos(a), p.z); }
// From the room to the camera, which looks down -z.
static float3 facing(float3 p, constant ViewSettings &view) {
    return around_z(around_x(around_y(p, -view.orbit * 2.0 * PI), view.tilt * 2.0 * PI), -view.roll * 2.0 * PI);
}

// And back again, for the camera even where a light looks.
static float3 leaving(float3 p, constant SolidSettings &set) {
    return around_y(around_x(around_z(p, set.seen_roll * 2.0 * PI), -set.seen_tilt * 2.0 * PI), set.seen_orbit * 2.0 * PI);
}

// Where copy `i` of `count` is, before spreading them out.
static float3 arranged(int how, uint i, float count) {
    float at = float(i), whole = ceil(count);
    if (whole < 1.5) return 0.0;
    switch (how) {
        case IN_RING: { float a = at / count * 2.0 * PI; return float3(sin(a), 0.0, cos(a)); }
        case IN_BALL: {
            float y = 1.0 - 2.0 * (at + 0.5) / whole, a = at * 2.39996323;
            return float3(sin(a) * sqrt(1.0 - y * y), y, cos(a) * sqrt(1.0 - y * y));
        }
        case IN_GRID: {
            float side = ceil(pow(whole, 1.0 / 3.0) - 0.001);
            float3 cell = float3(fmod(at, side), fmod(floor(at / side), side), floor(at / (side * side)));
            return cell - (side - 1.0) * 0.5;
        }
        case IN_SPIRAL: {
            float t = (at + 0.5) / whole, a = t * 6.0 * PI;
            return float3(sin(a) * 0.8, (t * 2.0 - 1.0) * 1.2, cos(a) * 0.8);
        }
        default: {
            uint seed = scramble(i + 1u);
            float a = chance(seed) * 2.0 * PI, y = chance(seed) * 2.0 - 1.0, r = pow(chance(seed), 1.0 / 3.0);
            return float3(sin(a) * sqrt(1.0 - y * y), y, cos(a) * sqrt(1.0 - y * y)) * r;
        }
    }
}

// Where up to four bones move a corner: each is three rows of a matrix.
static void move_by_bones(thread float3 &at, thread float3 &normal, uint which, uint shares, uint from_bone, constant float4 *bones) {
    float4 rows[3] = {float4(0.0), float4(0.0), float4(0.0)};
    for (uint n = 0; n < 4; n++) {
        float share = float(shares >> (n * 8) & 255) / 255.0;
        for (uint r = 0; r < 3; r++) rows[r] += bones[((which >> (n * 8) & 255) + from_bone) * 3 + r] * share;
    }
    float4 p = float4(at, 1.0);
    at = float3(dot(rows[0], p), dot(rows[1], p), dot(rows[2], p));
    normal = float3(dot(rows[0].xyz, normal), dot(rows[1].xyz, normal), dot(rows[2].xyz, normal));
}

// Lumps between 0 and 1 that go on forever.
static float lumps(float3 p) {
    float3 cell = floor(p), f = p - cell;
    f = f * f * (3.0 - 2.0 * f);
    float sum = 0.0;
    for (int n = 0; n < 8; n++) {
        int3 corner = int3(n & 1, n >> 1 & 1, n >> 2 & 1), at = int3(cell) + corner;
        uint seed = scramble(uint(at.x) * 73856093u ^ uint(at.y) * 19349663u ^ uint(at.z) * 83492791u);
        float3 share = float3(corner.x == 1 ? f.x : 1.0 - f.x, corner.y == 1 ? f.y : 1.0 - f.y, corner.z == 1 ? f.z : 1.0 - f.z);
        sum += chance(seed) * share.x * share.y * share.z;
    }
    return sum;
}

// The corner of the body for corner `v` of what is drawn. While it turns into another one, both share as many triangles
// as the larger has, so all of either are there at the ends.
static uint own_corner(uint v, constant SolidSettings &set) {
    if (set.other_tris < 0.5) return v;
    float all = max(set.own_tris, set.other_tris);
    return min(uint((float(v / 3) + 0.5) * set.own_tris / all), uint(set.own_tris) - 1u) * 3u + v % 3u;
}
static uint other_corner(uint v, constant SolidSettings &set) {
    float all = max(set.own_tris, set.other_tris);
    return (uint(set.other_first) + min(uint((float(v / 3) + 0.5) * set.other_tris / all), uint(set.other_tris) - 1u)) * 3u + v % 3u;
}
// How far one triangle is on the way there. Some leave sooner than others.
static float morphed(uint v, constant SolidSettings &set) {
    uint seed = scramble(v / 3 + 1u);
    return smoothstep(0.0, 1.0, saturate(set.morph * 1.4 - chance(seed) * 0.4));
}

// A corner where its bones take it, on the way to the other body.
static void rested(uint v, thread float3 &at, thread float3 &normal, const device Corner *corners, const device Corner *others, constant SolidSettings &set, constant float4 *bones) {
    const device Corner &c = corners[own_corner(v, set)];
    at = c.at; normal = c.normal;
    if (set.posed > 0.5 && c.weights != 0) move_by_bones(at, normal, c.bones, c.weights, 0u, bones);
    if (set.other_tris < 0.5) return;
    const device Corner &o = others[other_corner(v, set)];
    float3 there = o.at, way = o.normal;
    if (set.posed > 0.5 && o.weights != 0) move_by_bones(there, way, o.bones, o.weights, uint(set.other_bones), bones);
    float share = morphed(v, set);
    at = mix(at, there, share);
    normal = normalize(mix(normalize(normal), normalize(way), share) + 1e-5);
}

// Along which side a body is bent: up, across or deep.
static float3 swapped(float3 p, float along) { return along < 0.5 ? p : along < 1.5 ? p.yxz : p.xzy; }

// Bends a place of a body, whose normal there is `normal`.
static float3 bent(float3 p, float3 normal, constant SolidSettings &set) {
    float3 was = p, q = swapped(p, set.along);
    q.xz *= max(1.0 + set.taper * q.y, 0.0);
    q = around_y(q, set.twist * 2.0 * PI * q.y);
    float k = set.bend * 2.0 * PI;
    if (abs(k) > 1e-3) q = float3(1.0 / k - (1.0 / k - q.x) * cos(k * q.y), (1.0 / k - q.x) * sin(k * q.y), q.z);
    p = swapped(q, set.along);
    // Away from the middle where a body has hard edges, or it would come apart there.
    float3 out_ = set.way < 0.5 ? normalize(was + 1e-5) : set.way < 1.5 ? normal : float3(0.0, 0.0, 1.0);
    float lift = set.inflate + set.wave * sin(2.0 * PI * ((was.x + 0.35 * was.y + 0.35 * was.z) * set.wave_size - set.moved));
    if (set.noise != 0.0) lift += set.noise * (lumps(was * set.noise_size + float3(0.0, set.moved, 100.0)) * 2.0 - 1.0);
    p += out_ * lift;
    if (set.melt > 0.0) {
        float low = -1.0, fallen = p.y - set.melt * 2.4 * (0.35 + 0.65 * lumps(was * 3.0 + 50.0));
        p.y = max(fallen, low + 0.03 * (was.y + 1.0));
        p.xz *= 1.0 + set.melt * saturate(1.0 - (p.y - low) * 2.5);
    }
    if (set.jitter > 0.0) {
        uint seed = scramble(uint(int(floor(p.y * 9.0)) + 1000) * 977u + uint(int(floor(set.moved * 8.0)) + 100000));
        float much = chance(seed) - 0.5;
        if (chance(seed) < 0.4) p.x += much * set.jitter * 2.0;
    }
    if (set.blocky > 0.0) { float g = mix(26.0, 2.5, saturate(set.blocky)); p = floor(p * g + 0.5) / g; }
    return p;
}

// A corner as the body has it now, with all that changes its shape.
static void shaped(uint v, thread float3 &at, thread float3 &normal, const device Corner *corners, const device Corner *others, constant SolidSettings &set, constant float4 *bones) {
    rested(v, at, normal, corners, others, set, bones);
    if (set.deformed < 0.5) return;
    // The light follows from how the places right beside it move.
    float3 was = at, n = normalize(normal), right = normalize(cross(abs(n.y) < 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0), n)), up = cross(n, right);
    at = bent(was, n, set);
    float3 now = cross(bent(was + right * 0.01, n, set) - at, bent(was + up * 0.01, n, set) - at);
    normal = dot(now, now) > 1e-14 ? normalize(now) : n;
    if (set.explode == 0.0 && set.shrink == 0.0 && set.turn == 0.0) return;
    // Each triangle by itself, around its own middle.
    float3 middle = float3(0.0, 0.0, 0.0);
    for (uint k = 0; k < 3; k++) {
        float3 a, b;
        rested(v / 3 * 3 + k, a, b, corners, others, set, bones);
        middle += bent(a, normalize(b), set) / 3.0;
    }
    uint seed = scramble(v / 3 + 77u);
    float3 some = float3(chance(seed), 0.0, 0.0);
    some.y = chance(seed); some.z = chance(seed);
    float3 p = (at - middle) * max(1.0 - set.shrink, 0.0), turns = (some - 0.5) * 4.0 * PI * set.turn;
    p = around_x(around_y(p, turns.x), turns.y);
    normal = around_x(around_y(normal, turns.x), turns.y);
    at = middle + p + set.explode * (normalize(middle + 1e-4) * (0.4 + 1.2 * some.z) + (some - 0.5) * 0.6);
}

// Where corner `v` of copy `i` is in the room, and its normal there.
static float3 placed(uint v, uint i, thread float3 &normal, constant ViewSettings &view, const device Corner *corners, const device Corner *others, constant SolidSettings &set, constant float4 *bones) {
    float3 rests, way;
    shaped(v, rests, way, corners, others, set, bones);
    // Each a little ahead of the one before unless they go alike, and the last one grows as it comes.
    float own = float(i) * 0.137 * set.stagger, grown = saturate(set.copies - float(i));
    float spin = (view.spin + own) * 2.0 * PI, tumble = (view.tumble + own * 0.7) * 2.0 * PI;
    float lean = view.lean * 2.0 * PI;
    float3 at = around_z(around_x(around_y(rests * float3(set.wide, set.high, set.deep) * view.size * grown, spin), tumble), lean);
    normal = around_z(around_x(around_y(way * float3(set.high * set.deep, set.wide * set.deep, set.wide * set.high), spin), tumble), lean);
    if (set.faces > 0.5) { at = leaving(at, set); normal = leaving(normal, set); }
    at += arranged(int(set.arrange), i, set.copies) * view.spread;
    return at + float3(view.x, view.y, view.z);
}
// A place in the room as the camera sees it.
static float3 seen_from(float3 at, constant ViewSettings &view) {
    at = facing(at - float3(view.to_x, view.to_y, view.to_z), view);
    at.z -= view.distance;
    return at;
}
// And in the picture. The sun shines the same way everywhere, so from there nothing gets smaller.
static float4 projected(float3 at, constant ViewSettings &view) {
    if (view.parallel > 0.5) return float4(at.x * view.lens * view.aspect, at.y * view.lens, (-at.z - NEAR) / (FAR - NEAR), 1.0);
    return float4(at.x * view.lens * view.aspect, at.y * view.lens, (-at.z - NEAR) * FAR / (FAR - NEAR), -at.z);
}

vertex SolidVertex solid_vertex(uint v [[vertex_id]], uint i [[instance_id]], const device Corner *corners [[buffer(0)]],
                                constant ViewSettings &view [[buffer(1)]], constant SolidSettings &set [[buffer(2)]], constant float4 *bones [[buffer(3)]], const device Corner *others [[buffer(4)]]) {
    const device Corner &c = corners[own_corner(v, set)];
    float3 normal, at = seen_from(placed(v, i, normal, view, corners, others, set, bones), view);
    SolidVertex out;
    out.position = projected(at, view);
    out.normal = facing(normal, view);
    out.eye = -at;
    out.uv = c.uv;
    out.across = float3(v % 3 == 0, v % 3 == 1, v % 3 == 2);
    uint shows = set.all_lines > 0.5 ? 7u : c.edges;
    if (set.other_tris > 0.5 && set.all_lines < 0.5 && morphed(v, set) > 0.5) shows = others[other_corner(v, set)].edges;
    out.shows = float3(shows & 1, shows >> 1 & 1, shows >> 2 & 1);
    out.hue = set.hue + set.rainbow * float(i) / max(ceil(set.copies), 1.0);
    out.depth = -at.z;
    return out;
}

// For the shaders of surfaces.blood, which count these the same way.
struct SkinVertex {
    float4 position [[position]];
    float4 place [[user(locn0)]]; // on the body itself, and how deep it is
    float4 normal [[user(locn1)]]; // as the camera sees it, and the hue
    float4 eye [[user(locn2)]]; // the way to it, and which copy this is
    float4 room [[user(locn3)]]; // where it is in the room
    float4 uv [[user(locn4)]];
};
vertex SkinVertex skin_vertex(uint v [[vertex_id]], uint i [[instance_id]], const device Corner *corners [[buffer(0)]],
                              constant ViewSettings &view [[buffer(1)]], constant SolidSettings &set [[buffer(2)]], constant float4 *bones [[buffer(3)]], const device Corner *others [[buffer(4)]]) {
    const device Corner &c = corners[own_corner(v, set)];
    float3 normal, room = placed(v, i, normal, view, corners, others, set, bones), at = seen_from(room, view);
    SkinVertex out;
    out.place = float4(float3(c.at), -at.z);
    out.normal = float4(facing(normal, view), set.hue + set.rainbow * float(i) / max(ceil(set.copies), 1.0));
    out.eye = float4(-at, float(i));
    out.room = float4(room, 0.0);
    out.uv = float4(float2(c.uv), 0.0, 0.0);
    out.position = projected(at, view);
    return out;
}

static float3 paint(float light, float hue, float colour) {
    return max(from_oklab(float3(light, cos(hue * 2.0 * PI) * colour * 0.32, sin(hue * 2.0 * PI) * colour * 0.32)), 0.0);
}

// What things are made of, in the order of `MADE_OF` in materials.blood; 0 is without a material.
enum MadeOf : int { MADE_REAL = 1, MADE_GLASS, MADE_TOON, MADE_HOLOGRAM };
constant float SHADOW_SIZE = 2048.0;

// A studio to mirror where there is nothing else: a floor, a bright line around, and two large lamps.
static float3 studio(float3 way, float rough) {
    float soft = 0.06 + rough * 0.9;
    float sky = mix(0.03, 0.4, smoothstep(-0.3 - soft, 0.5 + soft, way.y));
    float around = 0.5 * exp(-abs(way.y + 0.05) * (16.0 - 13.0 * rough));
    float left = smoothstep(0.75 - soft, 0.75 + soft, dot(way, normalize(float3(-0.7, 0.55, 0.45)))), right = smoothstep(0.86 - soft, 0.86 + soft, dot(way, normalize(float3(0.8, 0.2, 0.3))));
    return (sky + around + 1.5 * left + 0.8 * right) * float3(1.0, 1.0, 1.0);
}

// How much of the light with a shadow reaches a place, 0 to 1.
static float reached(float3 at, float3 normal, constant ViewSettings &view, texture2d<float> shadow) {
    float4 p = float4(at, 1.0);
    float deep = -dot(view.shadow_z, p), texel = 2.0 / (view.shadow_lens * SHADOW_SIZE) * (view.shadow_parallel > 0.5 ? 1.0 : max(deep, 0.1));
    // A little off the surface, or it would shade itself.
    p.xyz += normal * texel * 2.0;
    deep = -dot(view.shadow_z, p) - texel - 0.01;
    float2 way = float2(dot(view.shadow_x, p), dot(view.shadow_y, p)) * view.shadow_lens / (view.shadow_parallel > 0.5 ? 1.0 : max(deep, NEAR));
    if (abs(way.x) >= 0.995 || abs(way.y) >= 0.995 || deep <= NEAR || deep >= FAR) return 1.0;
    float depth = view.shadow_parallel > 0.5 ? (deep - NEAR) / (FAR - NEAR) : (deep - NEAR) * FAR / ((FAR - NEAR) * deep);
    float2 place = float2(way.x * 0.5 + 0.5, 0.5 - way.y * 0.5) * SHADOW_SIZE - 0.5, start = floor(place), part = place - start;
    float sum = 0.0;
    for (int y = 0; y < 4; y++) {
        for (int x = 0; x < 4; x++) {
            float weight = (x == 0 ? 1.0 - part.x : x == 3 ? part.x : 1.0) * (y == 0 ? 1.0 - part.y : y == 3 ? part.y : 1.0);
            int2 cell = clamp(int2(start) + int2(x - 1, y - 1), int2(0, 0), int2(2047, 2047));
            sum += depth <= shadow.read(uint2(cell)).r ? weight : 0.0;
        }
    }
    return sum / 9.0;
}

// The light of lamp `n` at a place and the way to it. A lamp is its place and kind (0 sun, 1 lamp, 2 spot), its colour
// and reach, the way it shines and the cosine where its edge begins, and where that ends.
static float3 lit_by(int n, float3 at, float3 normal, thread float3 &way, constant ViewSettings &view, texture2d<float> shadow) {
    float4 where = view.lamps[n * 4], shine = view.lamps[n * 4 + 1], aim = view.lamps[n * 4 + 2], edge_ends = view.lamps[n * 4 + 3];
    way = -aim.xyz;
    float much = 1.0;
    if (where.w > 0.5) {
        float3 to = where.xyz - at;
        float far = length(to), left = saturate(1.0 - pow(far / max(shine.w, 0.01), 4.0));
        way = to / max(far, 1e-4);
        much = left * left / (1.0 + 4.0 * far * far / max(shine.w * shine.w, 0.01));
        if (where.w > 1.5) much *= smoothstep(edge_ends.x, max(aim.w, edge_ends.x + 1e-4), dot(-way, aim.xyz));
    }
    if (much > 0.0 && float(n) == view.shadow_lamp) much *= reached(at, normal, view, shadow);
    return shine.xyz * much;
}

struct Stuff { float metal, rough, glow, rim; int made; };

// A body in the light of its room. `base` is its colour, `glare` is what lies over it even where it is see-through.
static float3 lit_body(Stuff stuff, float3 base, float3 at, float3 normal, float3 eye, float hue, thread float3 &glare, constant ViewSettings &view, texture2d<float> shadow, constant SolidSettings &set) {
    int made = stuff.made, count = int(view.lamp_count);
    float across = saturate(dot(normal, eye)), rough = clamp(stuff.rough, 0.04, 1.0), metal = stuff.metal;
    if (made == MADE_GLASS) metal = 0.0;
    float3 first = mix(float3(0.04, 0.04, 0.04), base, metal), sum = 0.0;
    float a = rough * rough, a2 = a * a, k = (rough + 1.0) * (rough + 1.0) / 8.0;
    glare = 0.0;
    for (int n = 0; n < max(count, 1); n++) {
        float3 way = normalize(float3(view.lamp_x, view.lamp_y, view.lamp_z)), light = float3(1.0, 1.0, 1.0);
        if (count > 0) light = lit_by(n, at, normal, way, view, shadow);
        float falls = saturate(dot(normal, way));
        float3 between = normalize(way + eye);
        float face = saturate(dot(normal, between));
        if (made == MADE_TOON) {
            // Three even shades and one hard highlight.
            float peak = max(light.x, max(light.y, light.z)), shade = floor(saturate(falls * min(peak, 1.0)) * 2.99 + 0.35) / 3.0;
            sum += base * light / max(min(peak, 1.0), 1e-3) * shade;
            glare += light * smoothstep(0.0, 0.02, pow(face, 8.0 + 180.0 * (1.0 - rough)) - 0.5) * 0.7 * (1.0 - stuff.rough);
            continue;
        }
        float rounded = face * face * (a2 - 1.0) + 1.0, spread = a2 / (rounded * rounded);
        float shown = 1.0 / ((across * (1.0 - k) + k) * (falls * (1.0 - k) + k));
        float3 mirrored = first + (1.0 - first) * pow(1.0 - saturate(dot(between, eye)), 5.0);
        glare += min(spread * shown * 0.25, 40.0) * mirrored * falls * light * 0.32;
        sum += base * (1.0 - metal) * falls * light;
    }
    sum += base * (made == MADE_TOON ? 1.0 : 1.0 - metal) * view.ambient * (0.75 + 0.25 * normal.y);
    if (made == MADE_REAL || made == MADE_GLASS) {
        float3 edge_on = first + (max(float3(1.0 - rough, 1.0 - rough, 1.0 - rough), first) - first) * pow(1.0 - across, 5.0);
        glare += studio(reflect(-eye, normal), rough) * edge_on * view.ambient * 3.0;
    }
    glare += paint(0.7, hue + 0.12, set.colour) * pow(1.0 - across, 3.0) * stuff.rim + base * stuff.glow;
    if (made == MADE_TOON) { float ink = smoothstep(0.2, 0.3, across); sum *= ink; glare *= ink; }
    return sum;
}

// The shadow of a 3D picture, where enough of it is there.
fragment void cutout_fragment(SolidVertex in [[stage_in]], constant SolidSettings &set [[buffer(2)]], texture2d<half> drawing [[texture(0)]]) {
    constexpr sampler whole(filter::linear, address::clamp_to_edge);
    float2 uv = in.uv;
    if (dot(in.normal, in.eye) < 0.0) uv.x = 1.0 - uv.x;
    if (float(drawing.sample(whole, uv).a) * saturate(set.lines) < 0.5) discard_fragment();
}

fragment half4 solid_fragment(SolidVertex in [[stage_in]], bool front [[front_facing]], constant ViewSettings &view [[buffer(1)]], constant SolidSettings &set [[buffer(2)]],
                              texture2d<half> drawing [[texture(0)]], texture2d<float> shadow [[texture(1)]],
                              texture2d<half> bumps [[texture(2)]], texture2d<half> surface [[texture(3)]], texture2d<half> shine_on [[texture(4)]],
                              texture2d<float> coats [[texture(5)]], texture2d<float> coarses [[texture(6)]]) {
    constexpr sampler tiled(filter::linear, address::repeat), fine(filter::linear, mip_filter::linear, address::repeat);
    float3 base = paint(set.light, in.hue, set.colour);
    float3 normal = normalize(in.normal), eye = normalize(in.eye);
    float2 uv = in.uv;
    // The back of a card shows its picture the right way round too.
    if (dot(normal, eye) < 0.0) { normal = -normal; uv.x = 1.0 - uv.x; }
    if (set.picture > 0.5) {
        // For these the settings are how much it covers, the tint and the brightness. Its solid part comes first and hides what
        // is behind it, the soft rest after.
        constexpr sampler whole(filter::linear, address::clamp_to_edge);
        float4 c = float4(drawing.sample(whole, uv)) * saturate(set.lines);
        bool is_solid = c.a > 0.95;
        if (set.taken < 0.5 || is_solid != (set.part_shown < 1.5)) discard_fragment();
        float3 ink = paint(0.75, in.hue, 1.0), color = c.rgb * set.light * mix(float3(1.0, 1.0, 1.0), ink / max(max(ink.r, max(ink.g, ink.b)), 1e-3), saturate(set.colour));
        if (set.picture > 1.5) {
            Stuff paper = {0.0, 1.0, 0.0, 0.0, 0};
            float3 unused;
            color *= lit_body(paper, float3(1.0, 1.0, 1.0), -in.eye, normal, eye, 0.0, unused, view, shadow, set);
        }
        color *= exp(-view.fog * max(in.depth - view.fog_from, 0.0));
        return half4(half3(color), half(c.a));
    }
    // A model brings its own colours and pictures. A material from a cable goes over the rest of it.
    Stuff stuff = {view.metal, view.rough, view.glow, view.rim, int(view.made)};
    float alpha = 1.0;
    float3 shines = 0.0;
    if (set.part > 0.5) {
        int pictures = int(set.pictures);
        bool plain = stuff.made == 0;
        base = float3(set.part_r, set.part_g, set.part_b);
        alpha = set.part_a;
        if (plain) { stuff.made = MADE_REAL; stuff.metal = set.part_metal; stuff.rough = set.part_rough; stuff.glow = 0.0; stuff.rim = 0.0; }
        if ((pictures & 1) != 0) {
            float4 c = float4(drawing.sample(fine, in.uv));
            base *= c.rgb;
            alpha *= c.a;
        }
        if (set.cutoff > 0.0 && alpha < set.cutoff) discard_fragment();
        if ((pictures & 16) == 0) alpha = 1.0;
        if ((pictures & 2) != 0) {
            // How the picture lies on the surface follows from how both change from pixel to pixel.
            float3 bump = float4(bumps.sample(fine, in.uv)).xyz * 2.0 - 1.0;
            float3 a = dfdx(-in.eye), b = dfdy(-in.eye), u = cross(b, normal), v = cross(normal, a);
            float2 du = dfdx(in.uv), dv = dfdy(in.uv);
            // Rows of pixels may count either way.
            float side = dot(cross(a, b), normal) < 0.0 ? -1.0 : 1.0;
            float3 right = (u * du.x + v * dv.x) * side, up = (u * du.y + v * dv.y) * side;
            float size = max(dot(right, right), dot(up, up));
            // Pictures count down where bumps count up.
            if (size > 0.0) normal = normalize((right * bump.x - up * bump.y) / sqrt(size) + normal * max(bump.z, 0.05));
        }
        if (plain && (pictures & 4) != 0) { float4 s = float4(surface.sample(fine, in.uv)); stuff.rough *= s.g; stuff.metal *= s.b; }
        shines = float3(set.glow_r, set.glow_g, set.glow_b);
        if ((pictures & 8) != 0) shines *= float4(shine_on.sample(fine, in.uv)).rgb;
    }
    float3 own = 0.0; // light of its own
    if (set.painted > 0.5) {
        // A shader painted it just before. On the very edge that may have missed this pixel, but not all around it.
        int2 spot = int2(in.position.xy);
        float4 coat = coats.read(uint2(spot));
        for (int n = 0; n < 9 && coat.a <= 0.0; n++) {
            int2 other = clamp(int2(in.position.xy) + int2(n % 3 - 1, n / 3 - 1), int2(0), int2(coats.get_width(), coats.get_height()) - 1);
            float4 c = coats.read(uint2(other));
            if (c.a > 0.0) { coat = c; spot = other; }
        }
        float4 coarse = coarses.read(uint2(spot));
        // Where it left a hole there is nothing, or what lies behind.
        if (view.clear <= 0.0 && (coat.a <= 0.0 || in.depth < coat.a - 0.02 - fwidth(in.depth) * 2.0)) discard_fragment();
        base = coat.rgb;
        stuff.metal = coarse.r; stuff.rough = coarse.g; stuff.glow = coarse.b;
        alpha *= coarse.a;
    } else if (set.taken > 0.5) {
        half4 c = drawing.sample(tiled, uv);
        // Light that covers nothing shines on the body; the rest is painted on it.
        base = base * (1.0 - float(c.a)) * 0.35 + float3(c.rgb);
        own = float3(c.rgb) * 0.35;
    }
    float3 lamp = normalize(float3(view.lamp_x, view.lamp_y, view.lamp_z));
    float lit = saturate(dot(normal, lamp)) * 0.85 + 0.15 + 0.12 * normal.y;
    float shine = pow(saturate(dot(normal, normalize(lamp + eye))), 48.0) * (set.taken > 0.5 ? 0.2 : 0.6), rim = pow(1.0 - saturate(dot(normal, eye)), 3.0);
    float3 color = base * max(lit, 0.05) + own + shine + paint(0.7, in.hue + 0.12, set.colour) * rim * 0.45;

    // Clear bodies let what is behind them through; 0 is light that covers nothing.
    float cover_now = 1.0;
    float3 glare = 0.0;
    int made = stuff.made;
    if (made == MADE_HOLOGRAM) {
        float scan = 0.6 + 0.4 * sin(in.position.y * set.pixel * 1.1 + view.phase * 2.0 * PI), edge_on = pow(1.0 - saturate(dot(normal, eye)), 1.6);
        color = ((base + own) * (0.12 + 0.5 * view.glow) + paint(min(set.light + 0.1, 1.0), in.hue, set.colour) * edge_on * 1.3) * scan * (1.0 - view.clear * 0.8);
        cover_now = 0.0;
    } else if (made > 0 || view.lamp_count > 0.5) {
        color = lit_body(stuff, base, -in.eye, normal, eye, in.hue, glare, view, shadow, set);
        if (made == 0) glare += own;
        glare += shines;
        cover_now = (1.0 - view.clear) * alpha;
        if (made == MADE_GLASS) cover_now = saturate(cover_now * 0.3 + 0.7 * pow(1.0 - saturate(dot(normal, eye)), 3.0));
        color = color * cover_now + glare;
    }

    // How far the nearest edge is, in points.
    float3 high = set.pixel / max(fwidth(in.across), 1e-5), far = in.across * high; // `high` is its triangle
    far = mix(float3(1e4), far, in.shows);
    float d = min(far.x, min(far.y, far.z)), width = max(set.lines, 0.0) * clamp(4.0 / max(in.depth, 0.5), 0.35, 2.0);
    float line = width <= 0.0 ? 0.0 : saturate(width * 0.5 + 0.5 - d) + 0.3 * exp(-d / (width * 1.6));
    // Where edges lie closer than they are thick there would be nothing else.
    line *= saturate(min(high.x, min(high.y, high.z)) / max(width * 5.0, 1.0));
    float3 glow = paint(min(set.light + 0.12, 1.0), in.hue, set.colour) * line * 1.8;
    float haze = exp(-view.fog * max(in.depth - view.fog_from, 0.0));
    switch (int(set.look)) {
        case LINES_LOOK: return half4(half3((glow + own) * haze), 0.0h);
        case BOTH_LOOK: color = color * (set.taken > 0.5 || made > 0 ? 0.9 : 0.22) + glow; break;
        default: break;
    }
    return half4(half3(color * haze), half(cover_now));
}

struct WaySettings { float travel, turn, twist, bend, sides, rings, lanes, lines; };
struct TunnelSettings { float hue, rainbow, colour, light, taken; };

static float2 bends(float z, float much) { return much * float2(sin(z * 0.31) + 0.5 * sin(z * 0.17 + 1.0), cos(z * 0.27) + 0.5 * sin(z * 0.13)); }

// From the middle to the wall in this direction, as a share of the way: 1 on it.
static float wall_at(float2 q, float sides) {
    if (sides < 3.0) return length(q);
    float step = 2.0 * PI / sides, a = atan2(q.x, q.y);
    a -= step * (floor(a / step) + 0.5);
    return length(q) * cos(a) / cos(step * 0.5);
}

// A line of `width` at every whole number, as much of it as a pixel this large catches.
static float line_at(float x, float width, float pixel) {
    float d = abs(fract(x + 0.5) - 0.5), reach = 0.5 * width + 0.5 * pixel;
    return saturate((reach - d) / max(pixel, 1e-4)) * min(width / max(pixel, 1e-4), 1.0) + 0.25 * exp(-d / max(width, 0.004)) * exp(-pixel * 3.0);
}

fragment half4 tunnel_fragment(Screen in [[stage_in]], constant WaySettings &way [[buffer(1)]], constant TunnelSettings &set [[buffer(2)]], texture2d<half> drawing [[texture(0)]]) {
    constexpr sampler tiled(filter::linear, address::repeat);
    float2 p = float2(in.uv.x * 2.0 - 1.0, 1.0 - in.uv.y * 2.0) * float2(16.0 / 9.0, 1.0);
    float roll = way.turn * 2.0 * PI;
    p = float2(p.x * cos(roll) - p.y * sin(roll), p.x * sin(roll) + p.y * cos(roll));
    // Flying down the middle, looking a little ahead.
    float start = way.travel * 2.0, sides = floor(way.sides);
    float2 here = bends(start, way.bend), ahead = bends(start + 1.6, way.bend);
    float3 look = normalize(float3(ahead - here, 1.6)), right = normalize(cross(float3(0.0, 1.0, 0.0), look)), up = cross(look, right);
    float3 ray = normalize(look * 1.1 + right * p.x + up * p.y);
    float t = 0.0;
    float2 q = 0.0;
    float z = 0.0; // from the camera, so far down the way numbers stay exact
    for (int i = 0; i < 56; i++) {
        z = ray.z * t;
        q = here + ray.xy * t - bends(start + z, way.bend);
        float room = 1.0 - wall_at(q, sides);
        if (room < 0.002 || t > 40.0) break;
        t += max(room * 0.75, 0.004);
    }
    float haze = exp(-t * 0.11), pixel = t * 0.0011;
    float angle = atan2(q.x, q.y) / (2.0 * PI) + way.twist * z * 0.08 + way.twist * start * 0.08, along = start + z;
    float slant = max(abs(ray.z) / max(length(ray.xy), 0.05), 1.0);
    float rings = way.rings <= 0.0 ? 0.0 : line_at(along * way.rings, way.lines * way.rings, pixel * slant * way.rings);
    float lanes = floor(way.lanes), stripes = lanes < 1.0 ? 0.0 : line_at(angle * lanes, way.lines * lanes / (2.0 * PI), pixel * lanes / (2.0 * PI));
    float hue = set.hue + set.rainbow * sin(along * 0.35);
    float3 color = paint(set.light, hue, set.colour) * (rings + stripes) * 1.6 + paint(set.light * 0.35, hue + 0.06, set.colour) * 0.28;
    if (set.taken > 0.5) {
        // Four times around, as wide as it is high there.
        half4 c = drawing.sample(tiled, float2(angle * 4.0, along * 1.13), level(0.0));
        color = color * (1.0 - float(c.a)) + float3(c.rgb);
    }
    return half4(half3(color * haze), 1.0h);
}
)msl"
