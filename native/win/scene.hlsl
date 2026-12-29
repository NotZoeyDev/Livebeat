// The Direct3D twin of ../mac/scene.metal.inc and ../mac/solid.metal.inc: the same functions under the same names, in the
// same order. Change both together; `livebeat preview` on both systems shows whether they still agree.
//
// Metal reads `half` where this has `float`, and samples without mips unless a sampler asks for them, which is
// `SampleLevel(.., 0)` here. Matrices are written the same way and multiplied from the other side.

static const float2 HALF_CANVAS = float2(960.0, 540.0);
static const float PI = 3.14159265;

struct Settings { float a, b, c, d, e, f, g, h; };
struct SparkSettings { float size, hue, colour, light, taken; };
struct StirSettings { float amount, speed, push, swirl, currents, fall, life, seconds; };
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
struct WaySettings { float travel, turn, twist, bend, sides, rings, lanes, lines; };
struct TunnelSettings { float hue, rainbow, colour, light, taken; };

// Each entry point uses one of those that share a place.
cbuffer SettingsPlace : register(b0) { Settings set; };
cbuffer SparkPlace : register(b0) { SparkSettings spark_set; };
cbuffer StirPlace : register(b0) { StirSettings stir_set; };
cbuffer SolidPlace : register(b0) { SolidSettings solid_set; };
cbuffer TunnelPlace : register(b0) { TunnelSettings tunnel_set; };
cbuffer UsedPlace : register(b0) { float2 used; };
cbuffer ViewPlace : register(b1) { ViewSettings view; };
cbuffer WayPlace : register(b1) { WaySettings way; };
// `first` is what Direct3D leaves out of the instance number.
cbuffer DrawPlace : register(b2) { uint frame, first, from, anew; };
cbuffer BonePlace : register(b3) { float4 bones[1536]; }; // three for each, those of what a body turns into from 256 on

SamplerState smooth_mips : register(s0); // nothing outside
SamplerState edge : register(s1);
SamplerState folded : register(s2);
SamplerState tiled : register(s3);

// What the passes read. `run_pass` in engine.c binds the picture first, then the second or the smaller copies.
Texture2D<float4> sizes[7] : register(t0);
#define source sizes[0]
#define second sizes[1]

// --- Shapes ---

struct Shape {
    float2 at, size;
    float turned, rounded, stroke, glowing;
    float4 color;
    float detail, inner, light;
    uint kind;
};
#define DISC 0
#define BOX 1
#define POLYGON 2
#define STAR 3
#define ARC 4
#define GLYPH 5
#define PICTURE 6

StructuredBuffer<Shape> shapes : register(t8);
Texture2D<float4> letters : register(t9);
Texture2D<float4> shown : register(t10); // the one picture of this run

struct ShapeVertex {
    float4 position : SV_Position;
    float2 local : LOCAL;
    nointerpolation uint id : ID;
};

ShapeVertex place(Shape s, float2 local, uint id) {
    float c = cos(s.turned), n = sin(s.turned);
    float2 world = s.at + float2(local.x * c - local.y * n, local.x * n + local.y * c);
    ShapeVertex o;
    o.position = float4(world / HALF_CANVAS, 0.0, 1.0);
    o.local = local;
    o.id = id;
    return o;
}

ShapeVertex shape_vertex(uint v : SV_VertexID, uint instance : SV_InstanceID) {
    uint i = first + instance;
    Shape s = shapes[i];
    float2 corner = float2(v & 1, v >> 1) * 2.0 - 1.0;
    return place(s, corner * (s.size + s.stroke * 0.5 + s.glowing + 1.0), i);
}

// A hollow band around the edge of an outlined shape. Large outlines are mostly empty inside, and
// skipping that empty middle is the biggest saving there is. SEGMENTS + 1 pairs of vertices.
static const uint SEGMENTS = 48;
ShapeVertex band_vertex(uint v : SV_VertexID, uint instance : SV_InstanceID) {
    uint i = first + instance;
    Shape s = shapes[i];
    float reach = s.stroke * 0.5 + s.glowing + 1.0;
    float inside = s.size.x;
    if (s.kind == POLYGON) inside *= cos(PI / s.detail);
    if (s.kind == STAR) inside *= s.inner * cos(PI / s.detail);
    inside = max(inside - reach, 0.0);
    // An arc only needs the angles it covers, plus its round ends.
    float span = s.kind == ARC ? min(s.detail + 1.6 * reach / max(inside, 1.0), PI) : PI;
    float a = (float(v >> 1) / float(SEGMENTS) * 2.0 - 1.0) * span;
    // The outer edge is a polygon itself, pushed out so its flats still clear the shape.
    float r = (v & 1) ? (s.size.x + reach) / cos(span / float(SEGMENTS)) : inside;
    return place(s, float2(cos(a), sin(a)) * r, i);
}

// Folds the plane onto one side, with a corner straight up.
float polygon_distance(float2 p, float radius, float sides) {
    float turn = 2.0 * PI / sides;
    float a = atan2(p.x, p.y);
    a -= turn * (floor(a / turn) + 0.5);
    float2 q = length(p) * float2(abs(sin(a)), cos(a)) - radius * float2(sin(turn * 0.5), cos(turn * 0.5));
    return q.x > 0.0 ? length(q) : q.y;
}

float star_distance(float2 p, float radius, float tips, float inner) {
    float turn = PI / tips;
    float a = abs(frac(atan2(p.x, p.y) / (2.0 * turn) + 0.5) - 0.5) * 2.0 * turn;
    float2 q = length(p) * float2(sin(a), cos(a));
    float2 tip = float2(0.0, radius);
    float2 notch = radius * inner * float2(sin(turn), cos(turn));
    float2 side = notch - tip, d = q - tip;
    float2 nearest = d - side * saturate(dot(d, side) / dot(side, side));
    return length(nearest) * sign(side.x * d.y - side.y * d.x);
}

float arc_distance(float2 p, float radius, float half_sweep, float half_width) {
    float2 q = float2(p.x, abs(p.y));
    float2 end = float2(cos(half_sweep), sin(half_sweep));
    float along = q.x * end.y - q.y * end.x; // negative past the end
    return (along > 0.0 || half_sweep >= PI ? abs(length(q) - radius) : length(q - end * radius)) - half_width;
}

// How much shows at `x` across a letter or picture, as `Shape.wiped` in stage/shapes.blood packs it: what `detail` has
// after the point hides the right side when under a half, or else the left. `soft` is a pixel.
float wiped(float detail, float x, float soft) {
    float cut = frac(detail);
    if (cut == 0.0) return 1.0;
    return saturate((cut < 0.5 ? 1.0 - cut * 2.0 - x : x - cut * 2.0 + 1.0) / soft + 0.5);
}

float4 shape_fragment(ShapeVertex i) : SV_Target {
    Shape s = shapes[i.id];
    float2 p = i.local, size = s.size;
    float4 color = s.color;
    // How the picture lies on the screen, for its mips; asked for here as it must not depend on the kind.
    float2 across = ddx(p), down = ddy(p);
    float cover;
    [branch] if (s.kind == PICTURE) {
        float2 uv = float2(p.x, -p.y) / size * 0.5 + 0.5;
        uint bits = uint(s.inner);
        // Only one part of the picture, as `Shape.part` in stage/shapes.blood packs it.
        float2 parts = float2((bits >> 2) & 31, (bits >> 7) & 31) + 1.0;
        float shows = wiped(s.detail, uv.x, max(length(across), 1e-3) * 0.5 / size.x);
        if (bits >= 4) {
            // Parts side by side share their edge to the pixel, or there would be seams; turned ones have a soft edge.
            // The hair more gives a pixel with the cut right through its middle to one of the two.
            float2 q = abs(p) - size, at = uv + 0.0005 / size;
            if (s.turned == 0.0) shows *= at.x >= 0.0 && at.x < 1.0 && at.y >= 0.0 && at.y < 1.0 ? 1.0 : 0.0;
            else shows *= saturate(0.5 - max(q.x, q.y) / max(length(across), 1e-3));
            uv = (float2((bits >> 12) & 31, (bits >> 17) & 31) + uv) / parts;
        }
        if (bits & 1) uv.x = 1.0 - uv.x; // mirrored
        if (bits & 2) uv.y = 1.0 - uv.y; // upside down
        // Premultiplied already, and light in it that covers nothing must stay that way.
        float2 share = 0.5 / (size * parts);
        float4 texel = shown.SampleGrad(smooth_mips, uv, across * share, down * share);
        return float4(texel.rgb * color.rgb, texel.a * (1.0 - s.light)) * color.a * shows;
    }
    [branch] if (s.kind == GLYPH) {
        float2 uv = float2(p.x, -p.y) / size * 0.5 + 0.5;
        float2 share = float2(0.25 / 94.0, 0.5) / size;
        float shows = wiped(s.detail, uv.x, max(length(across), 1e-3) * 0.5 / size.x);
        // 94 printable characters in one row, each in the middle half of its cell.
        uv.x = (saturate(uv.x) * 0.5 + 0.25 + floor(s.detail) - 33.0) / 94.0;
        cover = letters.SampleGrad(smooth_mips, uv, across * share, down * share).r * shows;
    } else {
        float d;
        if (s.kind == DISC) d = length(p) - size.x;
        else if (s.kind == BOX) {
            float2 q = abs(p) - size + s.rounded;
            d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - s.rounded;
        } else if (s.kind == POLYGON) d = polygon_distance(p, size.x - s.rounded, s.detail) - s.rounded;
        else if (s.kind == STAR) d = star_distance(p, size.x, s.detail, s.inner);
        else d = arc_distance(p, size.x, s.detail, s.stroke * 0.5);
        if (s.stroke > 0.0 && s.kind != ARC) d = abs(d) - s.stroke * 0.5;
        cover = saturate(0.5 - d / max(length(across), 1e-3)); // sharp to the pixel at any size of the output
        if (s.glowing > 0.0) {
            float halo = saturate(1.0 - max(d, 0.0) / s.glowing);
            // Where another line goes on, as `join_lines` in sketch.blood says, its own glow takes over.
            float own = 1.0;
            if (s.kind == BOX && s.inner > 0.0) {
                uint goes_on = uint(s.inner);
                float2 past = float2(-p.x, p.x) - (size.x - s.rounded);
                // Softer further out, where a bend leaves a gap between the two.
                float soft = max(length(across), 1e-3) + abs(p.y) * 0.6;
                if (goes_on & 1) own *= saturate(0.5 - past.x / soft);
                if (goes_on & 2) own *= saturate(0.5 - past.y / soft);
            }
            cover = max(cover, halo * halo * halo * 0.55 * own);
        }
    }
    cover *= color.a;
    return float4(color.rgb * cover, cover * (1.0 - s.light));
}

struct Screen {
    float4 position : SV_Position;
    float2 uv : UV;
};
Screen screen_vertex(uint v : SV_VertexID) {
    float2 p = float2(v == 1 ? 3.0 : -1.0, v == 2 ? 3.0 : -1.0);
    Screen o;
    o.position = float4(p, 0.0, 1.0);
    o.uv = float2(p.x, -p.y) * 0.5 + 0.5;
    return o;
}

float4 here(Texture2D<float4> t, Screen i) { return t.Load(int3(i.position.xy, 0)); }
float peak_of(float3 c) { return max(max(c.r, c.g), c.b); }
float2 size_of(Texture2D<float4> t) {
    float2 size;
    t.GetDimensions(size.x, size.y);
    return size;
}

// Lays the new picture over what is left of the last result. Added light takes the brighter of
// the two rather than their sum: summing would make a still shape glow 1 / (1 - amount) times too
// bright, and white out everything with trails. a: amount, b: zoom, c: turn.
float4 trail_fragment(Screen i) : SV_Target {
    float2 p = (i.uv - 0.5) * HALF_CANVAS * 2.0 / set.b;
    float c = cos(set.c), s = sin(set.c);
    p = float2(p.x * c - p.y * s, p.x * s + p.y * c);
    // Subtracting a hair as well lets old light reach nothing instead of leaving a grey ghost.
    float4 old = max(second.SampleLevel(edge, p / (HALF_CANVAS * 2.0) + 0.5, 0) * set.a - 0.0008, 0.0);
    float4 fresh = here(source, i);
    float peak = max(peak_of(fresh.rgb), 0.0001);
    float added = saturate(1.0 - fresh.a / peak); // 1 for added light, 0 for something that covers
    float3 base = old.rgb * (1.0 - fresh.a);
    return float4(base + max(fresh.rgb - base * added, 0.0), fresh.a + old.a * (1.0 - fresh.a));
}

// a: strength.
float4 glow_fragment(Screen i) : SV_Target {
    float4 c = here(source, i);
    float3 bloom = sizes[1].SampleLevel(edge, i.uv, 0).rgb * 0.20 + sizes[2].SampleLevel(edge, i.uv, 0).rgb * 0.25
                 + sizes[3].SampleLevel(edge, i.uv, 0).rgb * 0.30 + sizes[4].SampleLevel(edge, i.uv, 0).rgb * 0.35;
    return float4(c.rgb + bloom * set.a, c.a);
}

// a: strength.
float4 vignette_fragment(Screen i) : SV_Target {
    float4 c = here(source, i);
    float2 p = (i.uv - 0.5) * HALF_CANVAS * 2.0;
    return float4(c.rgb * (1.0 - set.a * smoothstep(380.0, 1150.0, length(p))), c.a);
}

// Keeps the source where the mask is bright. a: 1 turns the mask inside out.
float4 mask_fragment(Screen i) : SV_Target {
    float3 m = saturate(here(second, i).rgb);
    float bright = (peak_of(m) + min(min(m.r, m.g), m.b)) * 0.5;
    return here(source, i) * lerp(bright, 1.0 - bright, set.a);
}

// How much of what is below a picture hides, for blending: light that covers nothing counts too.
float coverage(float4 c) { return max(c.a, saturate(peak_of(c.rgb))); }

// a: which way, b: how much of the front.
float4 blend_fragment(Screen i) : SV_Target {
    float4 b = here(source, i), f = here(second, i) * set.b;
    float cb = coverage(b), cf = coverage(f);
    float3 rest = b.rgb * (1.0 - cf) + f.rgb * (1.0 - cb), c;
    switch (int(set.a)) {
        case 0: c = b.rgb + f.rgb; break;                               // add
        case 1: c = b.rgb + f.rgb * (1.0 - saturate(b.rgb)); break;     // screen
        case 2: c = max(b.rgb, f.rgb); break;                           // lighten
        case 3: c = rest + b.rgb * f.rgb; break;                        // multiply
        case 4: c = rest + min(b.rgb * cf, f.rgb * cb); break;          // darken
        case 5: {                                                       // overlay
            float3 bs = saturate(b.rgb), fs = saturate(f.rgb);
            c = rest + (2.0 * bs <= cb ? 2.0 * bs * fs : cb * cf - 2.0 * (cb - bs) * (cf - fs));
            break;
        }
        case 6: c = rest + abs(b.rgb * cf - f.rgb * cb); break;         // difference
        default: c = f.rgb + b.rgb * (1.0 - f.a); break;                // cover
    }
    return float4(max(c, 0.0), b.a + f.a * (1.0 - b.a));
}

// Even steps in these three look like even steps to the eye: lightness, green to red, blue to yellow.
float3 to_oklab(float3 c) {
    float3 lms = mul(c, float3x3(0.4122214708, 0.2119034982, 0.0883024619, 0.5363325363, 0.6806995451, 0.2817188376,
                                 0.0514459929, 0.1073969566, 0.6299787005));
    lms = pow(max(lms, 0.0), 1.0 / 3.0);
    return mul(lms, float3x3(0.2104542553, 1.9779984951, 0.0259040371, 0.7936177850, -2.4285922050, 0.7827717662,
                             -0.0040720468, 0.4505937099, -0.8086757660));
}
float3 from_oklab(float3 c) {
    float3 lms = mul(c, float3x3(1.0, 1.0, 1.0, 0.3963377774, -0.1055613458, -0.0894841775, 0.2158037573, -0.0638541728, -1.2914855480));
    lms = lms * lms * lms;
    return mul(lms, float3x3(4.0767416621, -1.2684380046, -0.0041960863, -3.3077115913, 2.6097574011, -0.7034186147,
                             0.2309699292, -0.3413193965, 1.7076147010));
}

// a: hue in turns, b: saturation, c: brightness, d: contrast, e: invert.
float4 colour_fragment(Screen i) : SV_Target {
    float4 c = here(source, i);
    float3 lab = to_oklab(c.rgb);
    float s = sin(set.a * 2.0 * PI), k = cos(set.a * 2.0 * PI);
    lab.yz = float2(lab.y * k - lab.z * s, lab.y * s + lab.z * k) * set.b;
    lab.x = max((lab.x - 0.5) * set.d + 0.5, 0.0) * smoothstep(0.0, 0.02, lab.x);
    float3 made = max(from_oklab(lab), 0.0) * set.c;
    // The negative is of the whole picture, so what was empty turns white.
    return lerp(float4(made, c.a), float4(1.0 - saturate(made), 1.0), set.e);
}

// a: slices, b: turn, c: zoom, d: turn of the picture inside.
float4 kaleidoscope_fragment(Screen i) : SV_Target {
    float2 p = (i.uv - 0.5) * HALF_CANVAS * 2.0 / set.c;
    float slice = 2.0 * PI / max(floor(set.a), 1.0);
    float a = atan2(p.y, p.x) - set.b;
    a = abs(a - slice * floor(a / slice) - slice * 0.5) + set.d;
    return source.SampleLevel(folded, float2(cos(a), sin(a)) * length(p) / (HALF_CANVAS * 2.0) + 0.5, 0);
}

float4 smooth_sample(Texture2D<float4> t, float2 uv) {
    // A cubic spline out of four bilinear reads, or the small pictures would show as blocks.
    float2 size = size_of(t), at = uv * size - 0.5, f = frac(at);
    at -= f;
    float2 w0 = (1.0 - f) * (1.0 - f) * (1.0 - f) / 6.0, w1 = (4.0 - 6.0 * f * f + 3.0 * f * f * f) / 6.0;
    float2 w3 = f * f * f / 6.0, w2 = 1.0 - w0 - w1 - w3;
    float2 g0 = w0 + w1, g1 = w2 + w3;
    float2 h0 = (at - 0.5 + w1 / g0) / size, h1 = (at + 1.5 + w3 / g1) / size;
    return (t.SampleLevel(edge, h0, 0) * g0.x + t.SampleLevel(edge, float2(h1.x, h0.y), 0) * g1.x) * g0.y
         + (t.SampleLevel(edge, float2(h0.x, h1.y), 0) * g0.x + t.SampleLevel(edge, h1, 0) * g1.x) * g1.y;
}

// One of the smaller copies, as Direct3D 11 wants to know at once which texture is read.
float4 smooth_copy(uint copy, float2 uv) {
    [branch] switch (copy) {
        case 0: return smooth_sample(sizes[0], uv);
        case 1: return smooth_sample(sizes[1], uv);
        case 2: return smooth_sample(sizes[2], uv);
        case 3: return smooth_sample(sizes[3], uv);
        case 4: return smooth_sample(sizes[4], uv);
        case 5: return smooth_sample(sizes[5], uv);
        default: return smooth_sample(sizes[6], uv);
    }
}

// Metal turns negative numbers into 0 on the way to `uint`, and Direct3D does as well.
float speckle(float2 at, uint seed) {
    uint h = (uint(at.x) * 0x9E3779B1u) ^ (uint(at.y) * 0x85EBCA77u) ^ (seed * 0xC2B2AE3Du);
    h = (h ^ (h >> 15)) * 0x2C1B3C6Du;
    h = (h ^ (h >> 12)) * 0x297A2D39u;
    return float((h ^ (h >> 15)) & 0xFFFFFF) / 16777216.0;
}

// a: amount, b: soft, zoom or spin.
float4 blur_fragment(Screen i) : SV_Target {
    [branch] if (set.b < 0.5) {
        float level = set.a * 6.0;
        uint low = min(uint(level), 5u);
        float4 near = low == 0 ? here(source, i) : smooth_copy(low, i.uv);
        return lerp(near, smooth_copy(low + 1, i.uv), level - float(low));
    }
    static const int TAPS = 28;
    float2 p = (i.uv - 0.5) * HALF_CANVAS * 2.0;
    float jitter = speckle(i.position.xy, 0);
    float4 sum = 0.0;
    [loop] for (int n = 0; n < TAPS; n++) {
        float t = (float(n) + jitter) / float(TAPS) - 0.5;
        float a = set.b > 1.5 ? t * set.a * 0.8 : 0.0, k = set.b > 1.5 ? 1.0 : 1.0 + t * set.a * 0.7;
        float2 q = float2(p.x * cos(a) - p.y * sin(a), p.x * sin(a) + p.y * cos(a)) * k;
        sum += source.SampleLevel(edge, q / (HALF_CANVAS * 2.0) + 0.5, 0);
    }
    return sum / float(TAPS);
}

// a: points apart, b: direction, c: 1 grows from the centre instead.
float4 split_fragment(Screen i) : SV_Target {
    float2 off = set.a * (set.c > 0.5 ? (i.uv - 0.5) * 2.0 : float2(cos(set.b), -sin(set.b))) / (HALF_CANVAS * 2.0);
    float4 r = source.SampleLevel(edge, i.uv - off, 0), g = here(source, i), b = source.SampleLevel(edge, i.uv + off, 0);
    return float4(r.r, g.g, b.b, max(max(r.a, g.a), b.a));
}

// a: which side is kept: left, right, top, bottom, or a quarter for all four.
float4 mirror_fragment(Screen i) : SV_Target {
    float2 uv = i.uv, near = min(uv, 1.0 - uv);
    switch (int(set.a)) {
        case 0: uv.x = near.x; break;
        case 1: uv.x = 1.0 - near.x; break;
        case 2: uv.y = near.y; break;
        case 3: uv.y = 1.0 - near.y; break;
        default: uv = near; break;
    }
    return source.SampleLevel(edge, uv, 0);
}

// a: amount, b: slices, c: seed.
float4 glitch_fragment(Screen i) : SV_Target {
    uint seed = uint(set.c);
    // Slices of uneven height, so it does not look like a grid.
    float row = floor(i.uv.y * set.b + 1.5 * sin(i.uv.y * 9.0 + float(seed)));
    float torn = step(speckle(float2(row + 64.0, 1.0), seed), set.a * 0.75);
    float shift = (speckle(float2(row + 64.0, 2.0), seed) - 0.5) * 0.35 * set.a * torn;
    float apart = (0.002 + 0.012 * torn) * set.a;
    float2 uv = float2(frac(i.uv.x + shift), i.uv.y);
    float4 r = source.SampleLevel(edge, uv + float2(apart, 0.0), 0), g = source.SampleLevel(edge, uv, 0), b = source.SampleLevel(edge, uv - float2(apart, 0.0), 0);
    return float4(r.r, g.g, b.b, max(max(r.a, g.a), b.a));
}

// a: hue, b: how far it runs, c: colour, d: light at the start, e: at the end, f: turn, g: move, h: 1 for rings.
float4 gradient_fragment(Screen i) : SV_Target {
    float2 p = (i.uv - 0.5) * HALF_CANVAS * 2.0, along = float2(cos(set.f), -sin(set.f));
    float t = set.h > 0.5 ? length(p) / length(HALF_CANVAS) : dot(p, along) / (2.0 * dot(HALF_CANVAS, abs(along))) + 0.5;
    // There and back again, so it can move forever without a seam.
    t = 1.0 - abs(frac((t + set.g) * 0.5) * 2.0 - 1.0);
    float hue = (set.a + set.b * t) * 2.0 * PI;
    return float4(max(from_oklab(float3(lerp(set.d, set.e, t), cos(hue) * set.c, sin(hue) * set.c)), 0.0), 1.0);
}

// --- More effects ---

// How bright a colour looks, from 0 to 1.
float seen(float4 c) { return sqrt(saturate(peak_of(c.rgb))); }
// Points from the centre, and back.
float2 points_at(float2 uv) { return (uv - 0.5) * HALF_CANVAS * 2.0; }
float2 texels(float2 p) { return p / (HALF_CANVAS * 2.0) + 0.5; }
float2 turned(float2 p, float angle) { return float2(p.x * cos(angle) - p.y * sin(angle), p.x * sin(angle) + p.y * cos(angle)); }

float4 four_of(Texture2D<float4> t, float2 at, float4 near) {
    return 0.25 * (t.SampleLevel(edge, texels(at + near.xy), 0) + t.SampleLevel(edge, texels(at + near.zy), 0)
                 + t.SampleLevel(edge, texels(at + near.xw), 0) + t.SampleLevel(edge, texels(at + near.zw), 0));
}

// The mean colour of a square around `at`: four reads of the copy whose pixels are about a quarter of it.
// `run_pass` makes the copies this needs.
float4 mean(float2 at, float size) {
    uint copy = uint(clamp(floor(log2(size * 0.25)), 0.0, 6.0));
    float4 near = size * float4(-0.25, -0.25, 0.25, 0.25);
    [branch] switch (copy) {
        case 0: return four_of(sizes[0], at, near);
        case 1: return four_of(sizes[1], at, near);
        case 2: return four_of(sizes[2], at, near);
        case 3: return four_of(sizes[3], at, near);
        case 4: return four_of(sizes[4], at, near);
        case 5: return four_of(sizes[5], at, near);
        default: return four_of(sizes[6], at, near);
    }
}

// a: size, b: gap, h: 1 for hexagons.
float4 pixelate_fragment(Screen i) : SV_Target {
    float size = max(set.a, 1.0), away;
    float2 p = points_at(i.uv), at;
    if (set.h > 0.5) {
        // Two grids of rectangles; the nearer centre is the hexagon's.
        float2 cell = float2(1.0, 1.7320508) * size, one = (floor(p / cell) + 0.5) * cell, other = floor(p / cell + 0.5) * cell;
        at = dot(p - one, p - one) < dot(p - other, p - other) ? one : other;
        float2 q = abs(p - at);
        away = max(q.x, q.x * 0.5 + q.y * 0.8660254);
    } else {
        at = (floor(p / size) + 0.5) * size;
        float2 q = abs(p - at);
        away = max(q.x, q.y);
    }
    float4 c = mean(at, size);
    if (set.b > 0.0) c.rgb *= saturate(size * 0.5 * (1.0 - set.b) - away + 0.5);
    return c;
}

// a: size, b: turn, c: weight, h: dots, lines or squares.
float4 halftone_fragment(Screen i) : SV_Target {
    float2 p = turned(points_at(i.uv), set.b), cell = (floor(p / set.a) + 0.5) * set.a, q = p - cell;
    // Lines run on without steps.
    if (set.h == 1.0) cell.x = p.x;
    float4 c = mean(turned(cell, -set.b), set.a);
    float peak = peak_of(c.rgb), tone = seen(c) * set.c * set.a;
    float d = set.h == 0.0 ? length(q) - tone * 0.64 : set.h == 1.0 ? abs(q.y) - tone * 0.5 : max(abs(q.x), abs(q.y)) - tone * 0.5;
    // The size says how bright it is, so the ink is always full.
    return float4(c.rgb / max(peak, 1e-3) * (max(peak, 1.0) * saturate(0.5 - d) * smoothstep(0.0, 0.06, tone / set.a)), c.a);
}

// From empty to full, five rows of five each.
static const uint LETTERS[12] = {0, 4194304, 131200, 14336, 145536, 332096, 4539716, 18157905, 15255086, 11512810, 15396526, 33222335};

// a: size, b: how much darker dark ones are.
float4 ascii_fragment(Screen i) : SV_Target {
    float size = floor(set.a);
    float2 p = i.uv * HALF_CANVAS * 2.0, cell = floor(p / size);
    float4 c = mean((cell + 0.5) * size - HALF_CANVAS, size);
    float peak = peak_of(c.rgb), tone = seen(c);
    uint2 dots = uint2((p / size - cell) * 6.0);
    uint letter = LETTERS[min(uint(tone * 12.0), 11u)];
    bool on = all(dots < 5u) && ((letter >> (dots.y * 5 + dots.x)) & 1u);
    return float4(on ? c.rgb / max(peak, 1e-3) * (max(peak, 1.0) * lerp(1.0, tone, set.b)) : 0.0, c.a);
}

static const float2 AROUND[8] = {{-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0}, {-1, 1}, {0, 1}, {1, 1}};

// a: brightness, b: width, c: how much of the drawing stays.
float4 edges_fragment(Screen i) : SV_Target {
    float2 apart = set.b * 0.5 / (HALF_CANVAS * 2.0);
    float4 c = here(source, i);
    float3 near[8];
    float3 light = 0.0;
    [unroll] for (int k = 0; k < 8; k++) {
        float3 n = source.SampleLevel(edge, i.uv + AROUND[k] * apart, 0).rgb;
        light = max(light, n);
        near[k] = sqrt(saturate(n));
    }
    float3 x = near[2] + 2.0 * near[4] + near[7] - near[0] - 2.0 * near[3] - near[5];
    float3 y = near[5] + 2.0 * near[6] + near[7] - near[0] - 2.0 * near[1] - near[2];
    float strength = smoothstep(0.10, 1.0, sqrt(dot(x, x) + dot(y, y)));
    // The line has the colour of its bright side.
    float3 lit = light / max(peak_of(light), 1e-3) * (strength * set.a);
    return float4(c.rgb * set.c + lit, c.a * set.c);
}

// a: levels, b: softness.
float4 posterize_fragment(Screen i) : SV_Target {
    float4 c = here(source, i);
    float levels = floor(set.a);
    float3 t = sqrt(max(c.rgb, 0.0)) * levels, base = floor(t), part = t - base;
    float3 made = (base + smoothstep(0.5 - set.b * 0.5, 0.5 + set.b * 0.5 + 1e-3, part)) / levels;
    return float4(made * made, c.a);
}

// a: hue, b: how far it runs, c: colour, d: repeats, e: move, f: amount.
float4 recolour_fragment(Screen i) : SV_Target {
    float4 c = here(source, i);
    float light = pow(max(peak_of(c.rgb), 0.0), 1.0 / 3.0);
    float t = 1.0 - abs(frac((light * set.d + set.e) * 0.5) * 2.0 - 1.0), hue = (set.a + set.b * t) * 2.0 * PI;
    // Black and white have no colour.
    float vivid = set.c * 0.32 * smoothstep(0.0, 0.35, light) * (1.0 - 0.6 * smoothstep(0.8, 1.2, light));
    float3 made = max(from_oklab(float3(light * 0.92, cos(hue) * vivid, sin(hue) * vivid)), 0.0);
    return float4(lerp(c.rgb, made, set.f), c.a);
}

// a: amount, b: how many waves, c: where they are, h: waves, ripples, swirl, bulge or melt.
float4 warp_fragment(Screen i) : SV_Target {
    float2 p = points_at(i.uv);
    float r = length(p), close = PI * set.b / HALF_CANVAS.y;
    int how = int(set.h);
    if (how == 0) p += set.a * 120.0 * float2(sin(p.y * close + set.c), sin(p.x * close * 0.7 + set.c + 1.3));
    else if (how == 1) p += p / max(r, 1.0) * set.a * 120.0 * sin(r * close - set.c) * smoothstep(0.0, 80.0, r);
    else if (how == 2) { float k = saturate(1.0 - r / 1000.0); p = turned(p, set.a * 2.0 * PI * k * k); }
    else if (how == 3) { float k = saturate(1.0 - r / 800.0); p *= max(1.0 - set.a * k * k * (3.0 - 2.0 * k), 0.02); }
    else {
        [unroll] for (int m = 1; m < 4; m++) {
            float n = float(m);
            p += set.a * 130.0 / n * float2(sin(p.y * close * n * 0.35 + set.c + n * 2.1), cos(p.x * close * n * 0.4 - set.c + n * 4.7));
        }
    }
    return source.SampleLevel(folded, texels(p), 0);
}

// Another colour as far round the wheel as `by` says, and never brighter, or it would grow when it is fed back.
float3 hue_moved(float3 c, float by) {
    float n = sin(by), m = cos(by);
    float3 grey = dot(c, float3(1.0, 1.0, 1.0)) / 3.0;
    float3 made = max(grey + (c - grey) * m + (c.yzx - c.zxy) * (n * 0.57735), 0.0);
    return made * min(1.0, peak_of(c) / max(peak_of(made), 1e-4));
}

// One picture over another. Added light takes the brighter of the two, as in the trails.
float4 laid_over(float4 old, float4 fresh) {
    float added = saturate(1.0 - fresh.a / max(peak_of(fresh.rgb), 0.0001));
    float3 base = old.rgb * (1.0 - fresh.a);
    return float4(base + max(fresh.rgb - base * added, 0.0), fresh.a + old.a * (1.0 - fresh.a));
}

// The picture fed back into itself. a: how much stays, b: zoom, c: turn, d, e: shift to the right and up, f: hue,
// g: how far the copies have come, h: 0 feeds back the last result, 1 lays copies of the picture into each other.
float4 feedback_fragment(Screen i) : SV_Target {
    float2 p = points_at(i.uv);
    float4 fresh = here(source, i);
    if (set.h < 0.5) {
        float2 q = turned(p - float2(set.d, set.e), -set.c) / set.b;
        float4 old = second.SampleLevel(folded, texels(q), 0);
        // A hair less as well, so old light reaches nothing instead of leaving a grey ghost.
        return laid_over(max(float4(hue_moved(old.rgb, set.f), old.a) * set.a - 0.0008, 0.0), fresh);
    }
    float4 all = 0.0;
    // The smallest on top, or the largest would hide the others.
    [loop] for (int n = 0; n < 16; n++) {
        int k = set.b >= 1.0 ? n : 15 - n;
        float deep = float(k) - set.g, scale = pow(set.b, -deep);
        float shows = (k == 0 ? 1.0 - set.g : pow(max(set.a, 1e-4), deep)) * saturate(15.0 - deep);
        if (shows < 0.004) continue;
        float2 q = turned(p + float2(set.d, set.e) * deep, set.c * deep) / scale;
        float2 step = 0.25 / scale;
        float4 c = 0.0;
        // Four places in every pixel, or small copies would flicker.
        [unroll] for (int m = 0; m < 4; m++) {
            float2 r = q + step * float2(m & 1 ? 1.0 : -1.0, m & 2 ? 1.0 : -1.0);
            if (abs(r.x) < HALF_CANVAS.x && abs(r.y) < HALF_CANVAS.y) c += source.SampleLevel(edge, texels(r), 0) * 0.25;
        }
        all = laid_over(all, float4(hue_moved(c.rgb, set.f * deep), c.a) * shows);
    }
    return all;
}

// The light of the second picture is how high it is; the first bends down its slopes. a: amount, b: softness.
float4 displace_fragment(Screen i) : SV_Target {
    float2 slope = 0.0;
    [unroll] for (int k = 0; k < 8; k++) {
        float angle = float(k) * PI / 4.0;
        float2 out_to = float2(cos(angle), sin(angle));
        slope += out_to * (seen(second.SampleLevel(edge, i.uv + out_to * set.b / (HALF_CANVAS * 2.0), 0))
                         + seen(second.SampleLevel(edge, i.uv + out_to * set.b * 0.5 / (HALF_CANVAS * 2.0), 0)));
    }
    return source.SampleLevel(folded, i.uv - slope * 0.125 * set.a / (HALF_CANVAS * 2.0), 0);
}

static const float2 INSIDE[4] = {{-0.125, -0.375}, {0.375, -0.125}, {0.125, 0.375}, {-0.375, 0.125}};

// a: how many across, b: turn, c, d: shift to the right and up, h: plain, mirrored or bricks.
float4 tiles_fragment(Screen i) : SV_Target {
    float4 sum = 0.0;
    // Small tiles leave pixels out, so each place reads a few.
    [unroll] for (int k = 0; k < 4; k++) {
        float2 p = turned(points_at(i.uv) + INSIDE[k], set.b) / (HALF_CANVAS * 2.0) * set.a + 0.5 + float2(-set.c, set.d);
        if (set.h > 1.5) p.x += 0.5 * (floor(p.y) - 2.0 * floor(p.y * 0.5));
        sum += set.h == 1.0 ? source.SampleLevel(folded, p, 0) : source.SampleLevel(edge, frac(p), 0);
    }
    return sum * 0.25;
}

// a: curve, b: lines, c: noise, d: bleeding.
float4 tv_fragment(Screen i) : SV_Target {
    float2 p = i.uv * 2.0 - 1.0;
    p *= 1.0 + set.a * float2(0.10, 0.16) * p.yx * p.yx;
    // Written out, as `smoothstep` may not run backwards here.
    float2 rim = saturate((1.0 - abs(p)) / 0.015);
    rim = rim * rim * (3.0 - 2.0 * rim);
    float2 uv = p * 0.5 + 0.5;
    float row = floor(uv.y * 540.0);
    uv.x += (speckle(float2(row, 7.0), frame / 3) - 0.5) * 0.012 * set.c + (speckle(float2(floor(row / 45.0), 3.0), frame / 5) > 1.0 - set.c * 0.25 ? 0.03 * set.c : 0.0);
    float4 c = source.SampleLevel(edge, uv, 0);
    // Colour runs to the right of what it belongs to; the light stays sharp.
    float3 run = 0.0;
    [unroll] for (int k = 0; k < 6; k++) run += source.SampleLevel(edge, uv - float2((float(k) + 0.5) * set.d * 0.0035, 0.0), 0).rgb;
    run /= 6.0;
    float3 grey = float3(0.2126, 0.7152, 0.0722);
    float3 made = max(run + dot(c.rgb, grey) - dot(run, grey), 0.0);
    float2 at = i.uv * HALF_CANVAS * 2.0;
    made += (speckle(floor(at / 2.0), frame) - 0.35) * 0.35 * set.c;
    made *= (1.0 - set.b * 0.75 * (0.5 + 0.5 * cos(at.y * PI * 0.5))) * (1.0 + set.b * 0.45);
    made *= rim.x * rim.y * (1.0 - set.a * 0.45 * smoothstep(0.5, 1.5, length(p)));
    return float4(max(made, 0.0), c.a);
}

// a: brightness, b: length, c, d: where they come from.
float4 rays_fragment(Screen i) : SV_Target {
    static const int STEPS = 24;
    float4 c = here(source, i);
    float2 towards = texels(float2(set.c, -set.d)) - i.uv;
    float jitter = speckle(i.position.xy, 1);
    float3 sum = 0.0;
    [loop] for (int k = 0; k < STEPS; k++) {
        float t = (float(k) + jitter) / float(STEPS);
        float3 light = sizes[2].SampleLevel(edge, i.uv + towards * t * set.b, 0).rgb;
        // Only what is bright shines, or everything would turn into fog.
        sum += max(light - 0.35, 0.0) * (1.0 - t) * (1.0 - t);
    }
    return float4(c.rgb + sum * (3.0 * set.a / float(STEPS)), c.a);
}

// a: how much goes, b: softness, c: hue, h: the dark, the bright or one colour.
float4 cut_fragment(Screen i) : SV_Target {
    float4 c = here(source, i);
    float soft = set.b * 0.5 + 0.002, stays;
    if (set.h < 0.5) stays = smoothstep(set.a - soft, set.a + soft, seen(c) + 1e-3);
    else if (set.h < 1.5) stays = 1.0 - smoothstep(1.0 - set.a - soft, 1.0 - set.a + soft, seen(c));
    else {
        float3 lab = to_oklab(max(c.rgb, 0.0));
        float apart = abs(frac(atan2(lab.z, lab.y) / (2.0 * PI) - set.c + 0.5) - 0.5) * 2.0;
        // Greys belong to no colour.
        stays = max(smoothstep(set.a * 0.5 - soft * 0.4, set.a * 0.5 + soft * 0.4, apart), 1.0 - smoothstep(0.10, 0.22, length(lab.yz) / max(lab.x, 0.05)));
    }
    return c * stays;
}

// --- Particles ---

// The twin of `VizSpark` in viz.h. `age` runs from 0 to 1; under 0 it waits to be born. `tint` has the colour it
// took from a drawing, and an alpha of 1 while it is alive; it is four halves in two numbers.
struct Spark {
    float2 at, speed;
    float age, life;
    uint2 tint;
};
#define CENTRE 0
#define RING 1
#define BOTTOM 2
#define EVERYWHERE 3
#define A_DRAWING 4

float4 tint_of(uint2 t) { return float4(f16tof32(t.x), f16tof32(t.x >> 16), f16tof32(t.y), f16tof32(t.y >> 16)); }
uint2 tint_from(float4 c) { return uint2(f32tof16(c.r) | f32tof16(c.g) << 16, f32tof16(c.b) | f32tof16(c.a) << 16); }

uint scramble(uint v) {
    v = v * 747796405u + 2891336453u;
    v = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
    return (v >> 22u) ^ v;
}
float chance(inout uint seed) {
    seed = scramble(seed);
    return float(seed >> 8) / 16777216.0;
}

// Slow eddies, a few drifting waves on top of each other. They gather particles into veils.
float2 current(float2 p, float time) {
    p *= 0.0042;
    float2 flow = 0.0;
    float size = 1.0;
    [unroll] for (int i = 0; i < 3; i++) {
        float2 q = p + float2(sin(p.y * 0.9 + time * 0.31 + float(i) * 2.1), cos(p.x * 1.1 - time * 0.27 + float(i) * 4.7));
        flow += size * float2(-cos(q.y + time * 0.23), cos(q.x - time * 0.19));
        p = float2(p.x * 1.62 - p.y * 1.18, p.x * 1.18 + p.y * 1.62) + 3.7;
        size *= 0.6;
    }
    return flow;
}

RWStructuredBuffer<Spark> moving : register(u0);
StructuredBuffer<Spark> sparks : register(t8);

// Moves every particle of one node on by a frame.
[numthreads(64, 1, 1)]
void stir(uint3 thread : SV_DispatchThreadID) {
    uint id = thread.x, many, stride;
    moving.GetDimensions(many, stride);
    if (id >= many) return;
    Spark s = moving[id];
    uint seed = scramble(id ^ scramble(frame));
    float seconds = min(stir_set.seconds, 0.1);
    float4 tint = tint_of(s.tint);
    // At first they come one by one rather than as a single wave.
    if (anew) {
        s.at = s.speed = 0.0;
        s.age = -chance(seed);
        s.life = 1.0;
        tint = 0.0;
    }
    s.age += seconds / (max(stir_set.life, 0.05) * s.life);
    bool waits = s.age < 0.0;

    bool waited = tint.a == 0.0;
    bool gone = any(abs(s.at) > HALF_CANVAS + 140.0);
    [branch] if (!waits && (waited || gone || s.age >= 1.0)) {
        s.age = 0.0;
        tint.a = 0.0;
        waits = float(id) >= stir_set.amount;
        [branch] if (!waits) {
            float turn = chance(seed) * 2.0 * PI, pace = lerp(0.15, 1.0, chance(seed));
            float2 out_to = float2(cos(turn), sin(turn));
            if (from == CENTRE) s.at = out_to * 24.0 * sqrt(chance(seed));
            else if (from == RING) s.at = out_to * (300.0 + 6.0 * chance(seed));
            else if (from == BOTTOM) {
                s.at = float2((chance(seed) * 2.0 - 1.0) * HALF_CANVAS.x, -HALF_CANVAS.y - 10.0);
                out_to = float2(out_to.x * 0.25, 1.0);
            } else if (from == EVERYWHERE) {
                float x = chance(seed), y = chance(seed);
                s.at = (float2(x, y) * 2.0 - 1.0) * HALF_CANVAS;
            } else {
                // Most places in a drawing are empty, so each tries a few and waits a frame when all were.
                bool found = false;
                float2 size = size_of(source);
                [loop] for (int i = 0; i < 16 && !found; i++) {
                    float x = chance(seed), y = chance(seed);
                    float2 uv = float2(x, y);
                    float3 c = source.Load(int3(min(uv * size, size - 1.0), 0)).rgb;
                    float bright = peak_of(c);
                    if (bright >= 0.03 && chance(seed) <= bright) {
                        s.at = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) * HALF_CANVAS;
                        tint.rgb = c / max(bright, 1.0);
                        found = true;
                    }
                }
                waits = !found;
            }
            if (!waits) {
                s.speed = out_to * pace * stir_set.speed * (from == A_DRAWING ? 60.0 : 500.0);
                s.life = lerp(0.5, 1.5, chance(seed));
                tint.a = 1.0;
            }
        }
    }

    [branch] if (!waits) {
        float far = length(s.at);
        float2 outward = far > 1.0 ? s.at / far : normalize(s.speed + float2(0.001, 0.0));
        // Some are lighter than others, or a push would move them all as one plate.
        float light = lerp(0.3, 1.7, float(scramble(id) >> 8) / 16777216.0);
        float2 pull = outward * stir_set.push * 3200.0 * light / (1.0 + far / 600.0);
        pull += float2(-outward.y, outward.x) * stir_set.swirl * 700.0 - outward * abs(stir_set.swirl) * 260.0;
        pull += current(s.at, float(frame) / 60.0) * stir_set.currents * 420.0;
        pull.y -= stir_set.fall * 600.0;
        // What comes from a drawing holds its place for a while, so the drawing stays recognisable.
        if (from == A_DRAWING) pull *= lerp(0.06, 1.0, smoothstep(0.2, 0.7, s.age));
        s.speed = (s.speed + pull * seconds) * exp(-1.3 * seconds);
        s.at += s.speed * seconds;
    }
    s.tint = tint_from(tint);
    moving[id] = s;
}

struct SparkVertex {
    float4 position : SV_Position;
    float2 local : LOCAL;
    nointerpolation float2 reach : REACH; // half the length of its streak, and its radius
    nointerpolation float3 color : COLOR;
};

// A soft dot that light adds to, drawn out along its way when it is fast.
SparkVertex spark_vertex(uint v : SV_VertexID, uint i : SV_InstanceID) {
    Spark s = sparks[i];
    float4 tint = tint_of(s.tint);
    float own = float(scramble(i + 77u) >> 8) / 16777216.0;
    float wanted = spark_set.size * 0.5 * lerp(0.6, 1.6, own * own), radius = max(wanted, 1.0);
    float pace = length(s.speed), streak = pace * 0.011;
    float2 along = pace > 0.01 ? s.speed / pace : float2(1.0, 0.0);
    float2 local = (float2(v & 1, v >> 1) * 2.0 - 1.0) * float2(streak + radius, radius);
    float2 world = s.at + along * local.x + float2(-along.y, along.x) * local.y;
    float lit = smoothstep(0.0, 0.06, s.age) * (1.0 - smoothstep(0.45, 1.0, s.age));
    // Under a pixel it gets dimmer instead of smaller, and a streak spreads the same light out.
    lit *= (wanted / radius) * (wanted / radius) / (1.0 + 0.35 * streak / radius);
    // Most are faint and a few sparkle, and they change colour a little on their way.
    float rare = float(scramble(i + 991u) >> 8) / 16777216.0;
    lit *= 0.6 + 2.4 * pow(rare, 6.0);
    float hue = (spark_set.hue + (own - 0.5) * 0.2 + s.age * 0.12) * 2.0 * PI;
    float3 color = spark_set.taken > 0.5 ? tint.rgb * spark_set.light * 2.4
                 : max(from_oklab(float3(spark_set.light, cos(hue) * spark_set.colour * 0.32, sin(hue) * spark_set.colour * 0.32)), 0.0);
    SparkVertex o;
    bool hidden = tint.a == 0.0 || s.age < 0.0;
    o.position = hidden ? float4(0.0, 0.0, 0.0, 1.0) : float4(world / HALF_CANVAS, 0.0, 1.0);
    o.local = hidden ? 0.0 : local;
    o.reach = hidden ? 1.0 : float2(streak, radius);
    o.color = hidden ? 0.0 : color * lit;
    return o;
}

float4 spark_fragment(SparkVertex i) : SV_Target {
    float d = length(float2(max(abs(i.local.x) - i.reach.x, 0.0), i.local.y)) / i.reach.y;
    float soft = saturate(1.0 - d * d);
    return float4(i.color * soft * soft, 0.0);
}

// Fills the picture from the corner a smaller one was drawn in. `used`: its share of the width and height.
float4 stretch_fragment(Screen i) : SV_Target {
    float2 half_pixel = 0.5 / size_of(source);
    return source.SampleLevel(edge, min(i.uv * used, used - half_pixel), 0);
}

// As it is, at any size.
float4 show_fragment(Screen i) : SV_Target { return source.SampleLevel(edge, i.uv, 0); }

float4 shrink_fragment(Screen i) : SV_Target {
    float2 t = 1.0 / size_of(source);
    float4 sum = source.SampleLevel(edge, i.uv + t * float2(-1.0, -1.0), 0) + source.SampleLevel(edge, i.uv + t * float2(1.0, -1.0), 0)
               + source.SampleLevel(edge, i.uv + t * float2(-1.0, 1.0), 0) + source.SampleLevel(edge, i.uv + t * float2(1.0, 1.0), 0);
    return min(sum * 0.25, 16.0);
}

float3 to_srgb(float3 c) { return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(max(c, 0.0), 1.0 / 2.4) - 0.055; }

float3 going(float2 at) { return second.SampleLevel(folded, at, 0).rgb * set.b; }
float3 coming(float2 at) { return source.SampleLevel(folded, at, 0).rgb * set.a; }

// One scene on its way into another: `t` runs from 0, all of the one that goes, to 1, all of the new one.
// Backwards the two change places.
float3 change(int style, float t, float2 uv, bool back) {
    #define FROM(at) (back ? coming(at) : going(at))
    #define TO(at) (back ? going(at) : coming(at))
    float eased = t * t * (3.0 - 2.0 * t), middle = 1.0 - abs(t * 2.0 - 1.0);
    if (style == 2) return t < 0.5 ? FROM(uv) * (1.0 - t * 2.0) : TO(uv) * (t * 2.0 - 1.0);             // black
    if (style == 3) return lerp(t < 0.5 ? FROM(uv) : TO(uv), 1.3, pow(max(middle, 0.0), 4.0));          // flash
    if (style == 4) return lerp(TO(uv), FROM(uv), smoothstep(eased * 1.1 - 0.1, eased * 1.1, uv.x));    // wipe
    if (style == 5) {                                                                                   // slide
        float x = uv.x + eased;
        return x < 1.0 ? FROM(float2(x, uv.y)) : TO(float2(x - 1.0, uv.y));
    }
    if (style == 6) {                                                                                   // circle
        float far = length((uv - 0.5) * HALF_CANVAS * 2.0), edge_at = eased * (length(HALF_CANVAS) + 40.0);
        float3 c = lerp(TO(uv), FROM(uv), smoothstep(edge_at - 40.0, edge_at, far));
        return c + 0.9 * middle * float3(0.55, 0.4, 1.0) * exp(-abs(far - edge_at + 20.0) / 14.0);
    }
    if (style == 7) {                                                                                   // zoom
        float2 p = uv - 0.5;
        return lerp(FROM(p * (1.0 - eased * 0.75) + 0.5), TO(p * (1.0 + (1.0 - eased) * 0.8) + 0.5), smoothstep(0.25, 0.75, t));
    }
    if (style == 8) {                                                                                   // blocks
        float own = speckle(floor(uv * HALF_CANVAS * 2.0 / 60.0), 5);
        return lerp(FROM(uv), TO(uv), smoothstep(own * 0.8, own * 0.8 + 0.2, t));
    }
    if (style == 9) {                                                                                   // glitch
        float row = floor(uv.y * 22.0 + 1.5 * sin(uv.y * 9.0));
        bool gone = speckle(float2(row + 8.0, 3.0), frame / 4) < smoothstep(0.1, 0.9, t);
        float2 at = uv + float2((speckle(float2(row + 8.0, 4.0), frame / 4) - 0.5) * 0.35 * middle, 0.0), apart = float2(0.012 * middle, 0.0);
        return gone ? float3(TO(at + apart).r, TO(at).g, TO(at - apart).b) : float3(FROM(at + apart).r, FROM(at).g, FROM(at - apart).b);
    }
    return lerp(FROM(uv), TO(uv), t);                                                                   // fade
    #undef FROM
    #undef TO
}

// a: exposure. While the scene changes, `second` is the one that goes, b its exposure, c how far the new one is,
// from 0 to 1, d the transition, and e 1 when it turned around halfway and runs backwards.
float4 finish_fragment(Screen i) : SV_Target {
    float3 c;
    [branch] if (set.c >= 1.0) c = here(source, i).rgb * set.a;
    else {
        bool back = set.e > 0.5;
        c = change(int(set.d), back ? 1.0 - set.c : set.c, i.uv, back);
    }
    // Bends highlights over instead of clipping them, and lets very bright light turn white.
    float peak = max(max(c.r, c.g), max(c.b, 1e-5));
    float bent = peak < 0.7 ? peak : 1.0 - 0.3 * exp(-(peak - 0.7) / 0.3);
    c = to_srgb(lerp(c * (bent / peak), bent, saturate((peak - 1.0) / 6.0)));
    // Half a code value of noise hides banding in dark gradients.
    uint2 q = uint2(i.position.xy);
    uint h = (q.x * 0x9E3779B1u) ^ (q.y * 0x85EBCA77u) ^ (frame * 0xC2B2AE3Du);
    h = (h ^ (h >> 15)) * 0x2C1B3C6Du;
    c += (float((h ^ (h >> 13)) & 0xFFFF) / 65535.0 - 0.5) / 255.0;
    return float4(c, 1.0);
}

// --- 3D ---

// The twin of `VizCorner` in viz.h. Bit k of `edges` says whether the side across from corner k shows.
struct Corner {
    float3 at, normal;
    float2 uv;
    uint edges, bones, weights;
};
StructuredBuffer<Corner> corners : register(t8);
StructuredBuffer<Corner> others : register(t11); // of what a body turns into
#define IN_RING 0
#define IN_BALL 1
#define IN_GRID 2
#define IN_SPIRAL 3
#define LINES_LOOK 1
#define BOTH_LOOK 2

static const float NEAR = 0.05, FAR = 200.0;

struct SolidVertex {
    float4 position : SV_Position;
    float3 normal : NORMAL; // as the camera sees them
    float3 eye : EYE;
    float2 uv : UV;
    float3 across : ACROSS; // from each side of its triangle, 0 on it
    nointerpolation float3 shows : SHOWS;
    nointerpolation float hue : HUE;
    float depth : DEPTH;
};

float3 around_y(float3 p, float a) { return float3(p.x * cos(a) + p.z * sin(a), p.y, p.z * cos(a) - p.x * sin(a)); }
float3 around_x(float3 p, float a) { return float3(p.x, p.y * cos(a) - p.z * sin(a), p.y * sin(a) + p.z * cos(a)); }
float3 around_z(float3 p, float a) { return float3(p.x * cos(a) - p.y * sin(a), p.x * sin(a) + p.y * cos(a), p.z); }
// From the room to the camera, which looks down -z.
float3 facing(float3 p, ViewSettings view) {
    return around_z(around_x(around_y(p, -view.orbit * 2.0 * PI), view.tilt * 2.0 * PI), -view.roll * 2.0 * PI);
}

// And back again, for the camera even where a light looks.
float3 leaving(float3 p) {
    return around_y(around_x(around_z(p, solid_set.seen_roll * 2.0 * PI), -solid_set.seen_tilt * 2.0 * PI), solid_set.seen_orbit * 2.0 * PI);
}

// Where copy `i` of `count` is, before spreading them out.
float3 arranged(int how, uint i, float count) {
    float at = float(i), whole = ceil(count);
    if (whole < 1.5) return 0.0;
    if (how == IN_RING) { float a = at / count * 2.0 * PI; return float3(sin(a), 0.0, cos(a)); }
    if (how == IN_BALL) {
        float y = 1.0 - 2.0 * (at + 0.5) / whole, a = at * 2.39996323;
        return float3(sin(a) * sqrt(1.0 - y * y), y, cos(a) * sqrt(1.0 - y * y));
    }
    if (how == IN_GRID) {
        // In whole numbers: some GPUs make 3.0 / 3.0 a little less than 1, which is another cell.
        uint side = uint(ceil(pow(whole, 1.0 / 3.0) - 0.001));
        float3 cell = float3(i % side, i / side % side, i / (side * side));
        return cell - (float(side) - 1.0) * 0.5;
    }
    if (how == IN_SPIRAL) {
        float t = (at + 0.5) / whole, a = t * 6.0 * PI;
        return float3(sin(a) * 0.8, (t * 2.0 - 1.0) * 1.2, cos(a) * 0.8);
    }
    uint seed = scramble(i + 1u);
    float a = chance(seed) * 2.0 * PI, y = chance(seed) * 2.0 - 1.0, r = pow(chance(seed), 1.0 / 3.0);
    return float3(sin(a) * sqrt(1.0 - y * y), y, cos(a) * sqrt(1.0 - y * y)) * r;
}

// Where up to four bones move a corner: each is three rows of a matrix.
void move_by_bones(inout float3 at, inout float3 normal, uint which, uint shares, uint from_bone) {
    float4 rows[3] = {float4(0.0, 0.0, 0.0, 0.0), float4(0.0, 0.0, 0.0, 0.0), float4(0.0, 0.0, 0.0, 0.0)};
    for (uint n = 0; n < 4; n++) {
        float share = float(shares >> (n * 8) & 255) / 255.0;
        for (uint r = 0; r < 3; r++) rows[r] += bones[((which >> (n * 8) & 255) + from_bone) * 3 + r] * share;
    }
    float4 p = float4(at, 1.0);
    at = float3(dot(rows[0], p), dot(rows[1], p), dot(rows[2], p));
    normal = float3(dot(rows[0].xyz, normal), dot(rows[1].xyz, normal), dot(rows[2].xyz, normal));
}

// Lumps between 0 and 1 that go on forever.
float lumps(float3 p) {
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
uint own_corner(uint v) {
    if (solid_set.other_tris < 0.5) return v;
    float all = max(solid_set.own_tris, solid_set.other_tris);
    return min(uint((float(v / 3) + 0.5) * solid_set.own_tris / all), uint(solid_set.own_tris) - 1u) * 3u + v % 3u;
}
uint other_corner(uint v) {
    float all = max(solid_set.own_tris, solid_set.other_tris);
    return (uint(solid_set.other_first) + min(uint((float(v / 3) + 0.5) * solid_set.other_tris / all), uint(solid_set.other_tris) - 1u)) * 3u + v % 3u;
}
// How far one triangle is on the way there. Some leave sooner than others.
float morphed(uint v) {
    uint seed = scramble(v / 3 + 1u);
    return smoothstep(0.0, 1.0, saturate(solid_set.morph * 1.4 - chance(seed) * 0.4));
}

// A corner where its bones take it, on the way to the other body.
void rested(uint v, out float3 at, out float3 normal) {
    Corner c = corners[first + own_corner(v)];
    at = c.at; normal = c.normal;
    if (solid_set.posed > 0.5 && c.weights != 0) move_by_bones(at, normal, c.bones, c.weights, 0u);
    if (solid_set.other_tris < 0.5) return;
    Corner o = others[other_corner(v)];
    float3 there = o.at, way = o.normal;
    if (solid_set.posed > 0.5 && o.weights != 0) move_by_bones(there, way, o.bones, o.weights, uint(solid_set.other_bones));
    float share = morphed(v);
    at = lerp(at, there, share);
    normal = normalize(lerp(normalize(normal), normalize(way), share) + 1e-5);
}

// Along which side a body is bent: up, across or deep.
float3 swapped(float3 p, float along) { return along < 0.5 ? p : along < 1.5 ? p.yxz : p.xzy; }

// Bends a place of a body, whose normal there is `normal`.
float3 bent(float3 p, float3 normal) {
    float3 was = p, q = swapped(p, solid_set.along);
    q.xz *= max(1.0 + solid_set.taper * q.y, 0.0);
    q = around_y(q, solid_set.twist * 2.0 * PI * q.y);
    float k = solid_set.bend * 2.0 * PI;
    if (abs(k) > 1e-3) q = float3(1.0 / k - (1.0 / k - q.x) * cos(k * q.y), (1.0 / k - q.x) * sin(k * q.y), q.z);
    p = swapped(q, solid_set.along);
    // Away from the middle where a body has hard edges, or it would come apart there.
    float3 out_ = solid_set.way < 0.5 ? normalize(was + 1e-5) : solid_set.way < 1.5 ? normal : float3(0.0, 0.0, 1.0);
    float lift = solid_set.inflate + solid_set.wave * sin(2.0 * PI * ((was.x + 0.35 * was.y + 0.35 * was.z) * solid_set.wave_size - solid_set.moved));
    if (solid_set.noise != 0.0) lift += solid_set.noise * (lumps(was * solid_set.noise_size + float3(0.0, solid_set.moved, 100.0)) * 2.0 - 1.0);
    p += out_ * lift;
    if (solid_set.melt > 0.0) {
        float low = -1.0, fallen = p.y - solid_set.melt * 2.4 * (0.35 + 0.65 * lumps(was * 3.0 + 50.0));
        p.y = max(fallen, low + 0.03 * (was.y + 1.0));
        p.xz *= 1.0 + solid_set.melt * saturate(1.0 - (p.y - low) * 2.5);
    }
    if (solid_set.jitter > 0.0) {
        uint seed = scramble(uint(int(floor(p.y * 9.0)) + 1000) * 977u + uint(int(floor(solid_set.moved * 8.0)) + 100000));
        float much = chance(seed) - 0.5;
        if (chance(seed) < 0.4) p.x += much * solid_set.jitter * 2.0;
    }
    if (solid_set.blocky > 0.0) { float g = lerp(26.0, 2.5, saturate(solid_set.blocky)); p = floor(p * g + 0.5) / g; }
    return p;
}

// A corner as the body has it now, with all that changes its shape.
void shaped(uint v, out float3 at, out float3 normal) {
    rested(v, at, normal);
    if (solid_set.deformed < 0.5) return;
    // The light follows from how the places right beside it move.
    float3 was = at, n = normalize(normal), right = normalize(cross(abs(n.y) < 0.9 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0), n)), up = cross(n, right);
    at = bent(was, n);
    float3 now = cross(bent(was + right * 0.01, n) - at, bent(was + up * 0.01, n) - at);
    normal = dot(now, now) > 1e-14 ? normalize(now) : n;
    if (solid_set.explode == 0.0 && solid_set.shrink == 0.0 && solid_set.turn == 0.0) return;
    // Each triangle by itself, around its own middle.
    float3 middle = float3(0.0, 0.0, 0.0);
    for (uint k = 0; k < 3; k++) {
        float3 a, b;
        rested(v / 3 * 3 + k, a, b);
        middle += bent(a, normalize(b)) / 3.0;
    }
    uint seed = scramble(v / 3 + 77u);
    float3 some = float3(chance(seed), 0.0, 0.0);
    some.y = chance(seed); some.z = chance(seed);
    float3 p = (at - middle) * max(1.0 - solid_set.shrink, 0.0), turns = (some - 0.5) * 4.0 * PI * solid_set.turn;
    p = around_x(around_y(p, turns.x), turns.y);
    normal = around_x(around_y(normal, turns.x), turns.y);
    at = middle + p + solid_set.explode * (normalize(middle + 1e-4) * (0.4 + 1.2 * some.z) + (some - 0.5) * 0.6);
}

// Where corner `v` of copy `i` is in the room, and its normal there.
float3 placed(uint v, uint i, out float3 normal) {
    float3 rests, way;
    shaped(v, rests, way);
    // Each a little ahead of the one before unless they go alike, and the last one grows as it comes.
    float own = float(i) * 0.137 * solid_set.stagger, grown = saturate(solid_set.copies - float(i));
    float spin = (view.spin + own) * 2.0 * PI, tumble = (view.tumble + own * 0.7) * 2.0 * PI;
    float lean = view.lean * 2.0 * PI;
    float3 at = around_z(around_x(around_y(rests * float3(solid_set.wide, solid_set.high, solid_set.deep) * view.size * grown, spin), tumble), lean);
    normal = around_z(around_x(around_y(way * float3(solid_set.high * solid_set.deep, solid_set.wide * solid_set.deep, solid_set.wide * solid_set.high), spin), tumble), lean);
    if (solid_set.faces > 0.5) { at = leaving(at); normal = leaving(normal); }
    at += arranged(int(solid_set.arrange), i, solid_set.copies) * view.spread;
    return at + float3(view.x, view.y, view.z);
}
// A place in the room as the camera sees it.
float3 seen_from(float3 at) {
    at = facing(at - float3(view.to_x, view.to_y, view.to_z), view);
    at.z -= view.distance;
    return at;
}
// And in the picture. The sun shines the same way everywhere, so from there nothing gets smaller.
float4 projected(float3 at) {
    if (view.parallel > 0.5) return float4(at.x * view.lens * view.aspect, at.y * view.lens, (-at.z - NEAR) / (FAR - NEAR), 1.0);
    return float4(at.x * view.lens * view.aspect, at.y * view.lens, (-at.z - NEAR) * FAR / (FAR - NEAR), -at.z);
}

SolidVertex solid_vertex(uint v : SV_VertexID, uint i : SV_InstanceID) {
    // A part of a model begins somewhere among its corners.
    Corner c = corners[first + own_corner(v)];
    float3 normal, at = seen_from(placed(v, i, normal));
    SolidVertex o;
    o.position = projected(at);
    o.normal = facing(normal, view);
    o.eye = -at;
    o.uv = c.uv;
    o.across = float3(v % 3 == 0, v % 3 == 1, v % 3 == 2);
    uint shows = solid_set.all_lines > 0.5 ? 7u : c.edges;
    if (solid_set.other_tris > 0.5 && solid_set.all_lines < 0.5 && morphed(v) > 0.5) shows = others[other_corner(v)].edges;
    o.shows = float3(shows & 1, shows >> 1 & 1, shows >> 2 & 1);
    o.hue = solid_set.hue + solid_set.rainbow * float(i) / max(ceil(solid_set.copies), 1.0);
    o.depth = -at.z;
    return o;
}

// For the shaders of surfaces.blood, which count these the same way.
struct SkinVertex {
    float4 place : TEXCOORD0; // on the body itself, and how deep it is
    float4 normal : TEXCOORD1; // as the camera sees it, and the hue
    float4 eye : TEXCOORD2; // the way to it, and which copy this is
    float4 room : TEXCOORD3; // where it is in the room
    float4 uv : TEXCOORD4;
    float4 position : SV_Position;
};
SkinVertex skin_vertex(uint v : SV_VertexID, uint i : SV_InstanceID) {
    Corner c = corners[first + own_corner(v)];
    float3 normal, room = placed(v, i, normal), at = seen_from(room);
    SkinVertex o;
    o.place = float4(c.at, -at.z);
    o.normal = float4(facing(normal, view), solid_set.hue + solid_set.rainbow * float(i) / max(ceil(solid_set.copies), 1.0));
    o.eye = float4(-at, float(i));
    o.room = float4(room, 0.0);
    o.uv = float4(c.uv, 0.0, 0.0);
    o.position = projected(at);
    return o;
}

float3 paint(float light, float hue, float colour) {
    return max(from_oklab(float3(light, cos(hue * 2.0 * PI) * colour * 0.32, sin(hue * 2.0 * PI) * colour * 0.32)), 0.0);
}

// What things are made of, in the order of `MADE_OF` in materials.blood; 0 is without a material.
#define MADE_REAL 1
#define MADE_GLASS 2
#define MADE_TOON 3
#define MADE_HOLOGRAM 4
#define SHADOW_SIZE 2048.0

// A studio to mirror where there is nothing else: a floor, a bright line around, and two large lamps.
float3 studio(float3 way, float rough) {
    float soft = 0.06 + rough * 0.9;
    float sky = lerp(0.03, 0.4, smoothstep(-0.3 - soft, 0.5 + soft, way.y));
    float around = 0.5 * exp(-abs(way.y + 0.05) * (16.0 - 13.0 * rough));
    float left = smoothstep(0.75 - soft, 0.75 + soft, dot(way, normalize(float3(-0.7, 0.55, 0.45)))), right = smoothstep(0.86 - soft, 0.86 + soft, dot(way, normalize(float3(0.8, 0.2, 0.3))));
    return (sky + around + 1.5 * left + 0.8 * right) * float3(1.0, 1.0, 1.0);
}

// How much of the light with a shadow reaches a place, 0 to 1.
float reached(float3 at, float3 normal) {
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
            sum += depth <= sizes[1].Load(int3(cell, 0)).r ? weight : 0.0;
        }
    }
    return sum / 9.0;
}

// The light of lamp `n` at a place and the way to it. A lamp is its place and kind (0 sun, 1 lamp, 2 spot), its colour
// and reach, the way it shines and the cosine where its edge begins, and where that ends.
float3 lit_by(int n, float3 at, float3 normal, inout float3 way) {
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
    if (much > 0.0 && float(n) == view.shadow_lamp) much *= reached(at, normal);
    return shine.xyz * much;
}

struct Stuff { float metal, rough, glow, rim; int made; };

// A body in the light of its room. `base` is its colour, `glare` is what lies over it even where it is see-through.
float3 lit_body(Stuff stuff, float3 base, float3 at, float3 normal, float3 eye, float hue, out float3 glare) {
    int made = stuff.made, count = int(view.lamp_count);
    float across = saturate(dot(normal, eye)), rough = clamp(stuff.rough, 0.04, 1.0), metal = stuff.metal;
    if (made == MADE_GLASS) metal = 0.0;
    float3 first = lerp(float3(0.04, 0.04, 0.04), base, metal), sum = 0.0;
    float a = rough * rough, a2 = a * a, k = (rough + 1.0) * (rough + 1.0) / 8.0;
    glare = 0.0;
    for (int n = 0; n < max(count, 1); n++) {
        float3 way = normalize(float3(view.lamp_x, view.lamp_y, view.lamp_z)), light = float3(1.0, 1.0, 1.0);
        if (count > 0) light = lit_by(n, at, normal, way);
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
    glare += paint(0.7, hue + 0.12, solid_set.colour) * pow(1.0 - across, 3.0) * stuff.rim + base * stuff.glow;
    if (made == MADE_TOON) { float ink = smoothstep(0.2, 0.3, across); sum *= ink; glare *= ink; }
    return sum;
}

// The shadow of a 3D picture, where enough of it is there.
void cutout_fragment(SolidVertex i) {
    float2 uv = i.uv;
    if (dot(i.normal, i.eye) < 0.0) uv.x = 1.0 - uv.x;
    if (sizes[0].SampleLevel(edge, uv, 0).a * saturate(solid_set.lines) < 0.5) discard;
}

float4 solid_fragment(SolidVertex i) : SV_Target {
    float3 base = paint(solid_set.light, i.hue, solid_set.colour);
    float3 normal = normalize(i.normal), eye = normalize(i.eye);
    float2 uv = i.uv;
    // The back of a card shows its picture the right way round too.
    if (dot(normal, eye) < 0.0) { normal = -normal; uv.x = 1.0 - uv.x; }
    if (solid_set.picture > 0.5) {
        // For these the settings are how much it covers, the tint and the brightness. Its solid part comes first and hides what
        // is behind it, the soft rest after.
        
        float4 c = source.SampleLevel(edge, uv, 0) * saturate(solid_set.lines);
        bool is_solid = c.a > 0.95;
        if (solid_set.taken < 0.5 || is_solid != (solid_set.part_shown < 1.5)) discard;
        float3 ink = paint(0.75, i.hue, 1.0), color = c.rgb * solid_set.light * lerp(float3(1.0, 1.0, 1.0), ink / max(max(ink.r, max(ink.g, ink.b)), 1e-3), saturate(solid_set.colour));
        if (solid_set.picture > 1.5) {
            Stuff paper = {0.0, 1.0, 0.0, 0.0, 0};
            float3 unused;
            color *= lit_body(paper, float3(1.0, 1.0, 1.0), -i.eye, normal, eye, 0.0, unused);
        }
        color *= exp(-view.fog * max(i.depth - view.fog_from, 0.0));
        return float4(color, c.a);
    }
    // A model brings its own colours and pictures. A material from a cable goes over the rest of it.
    Stuff stuff = {view.metal, view.rough, view.glow, view.rim, int(view.made)};
    float alpha = 1.0;
    float3 shines = 0.0;
    if (solid_set.part > 0.5) {
        int pictures = int(solid_set.pictures);
        bool plain = stuff.made == 0;
        base = float3(solid_set.part_r, solid_set.part_g, solid_set.part_b);
        alpha = solid_set.part_a;
        if (plain) { stuff.made = MADE_REAL; stuff.metal = solid_set.part_metal; stuff.rough = solid_set.part_rough; stuff.glow = 0.0; stuff.rim = 0.0; }
        if ((pictures & 1) != 0) {
            float4 c = sizes[0].Sample(tiled, i.uv);
            base *= c.rgb;
            alpha *= c.a;
        }
        if (solid_set.cutoff > 0.0 && alpha < solid_set.cutoff) discard;
        if ((pictures & 16) == 0) alpha = 1.0;
        if ((pictures & 2) != 0) {
            // How the picture lies on the surface follows from how both change from pixel to pixel.
            float3 bump = sizes[2].Sample(tiled, i.uv).xyz * 2.0 - 1.0;
            float3 a = ddx(-i.eye), b = ddy(-i.eye), u = cross(b, normal), v = cross(normal, a);
            float2 du = ddx(i.uv), dv = ddy(i.uv);
            // Rows of pixels may count either way.
            float side = dot(cross(a, b), normal) < 0.0 ? -1.0 : 1.0;
            float3 right = (u * du.x + v * dv.x) * side, up = (u * du.y + v * dv.y) * side;
            float size = max(dot(right, right), dot(up, up));
            // Pictures count down where bumps count up.
            if (size > 0.0) normal = normalize((right * bump.x - up * bump.y) / sqrt(size) + normal * max(bump.z, 0.05));
        }
        if (plain && (pictures & 4) != 0) { float4 s = sizes[3].Sample(tiled, i.uv); stuff.rough *= s.g; stuff.metal *= s.b; }
        shines = float3(solid_set.glow_r, solid_set.glow_g, solid_set.glow_b);
        if ((pictures & 8) != 0) shines *= sizes[4].Sample(tiled, i.uv).rgb;
    }
    float3 own = 0.0; // light of its own
    if (solid_set.painted > 0.5) {
        // A shader painted it just before. On the very edge that may have missed this pixel, but not all around it.
        int2 spot = int2(i.position.xy);
        uint across, down;
        sizes[5].GetDimensions(across, down);
        float4 coat = sizes[5].Load(int3(spot, 0));
        for (int n = 0; n < 9 && coat.a <= 0.0; n++) {
            int2 other = clamp(int2(i.position.xy) + int2(n % 3 - 1, n / 3 - 1), int2(0, 0), int2(across, down) - 1);
            float4 c = sizes[5].Load(int3(other, 0));
            if (c.a > 0.0) { coat = c; spot = other; }
        }
        float4 coarse = sizes[6].Load(int3(spot, 0));
        // Where it left a hole there is nothing, or what lies behind.
        if (view.clear <= 0.0 && (coat.a <= 0.0 || i.depth < coat.a - 0.02 - fwidth(i.depth) * 2.0)) discard;
        base = coat.rgb;
        stuff.metal = coarse.r; stuff.rough = coarse.g; stuff.glow = coarse.b;
        alpha *= coarse.a;
    } else if (solid_set.taken > 0.5) {
        float4 c = source.SampleLevel(tiled, uv, 0);
        // Light that covers nothing shines on the body; the rest is painted on it.
        base = base * (1.0 - c.a) * 0.35 + c.rgb;
        own = c.rgb * 0.35;
    }
    float3 lamp = normalize(float3(view.lamp_x, view.lamp_y, view.lamp_z));
    float lit = saturate(dot(normal, lamp)) * 0.85 + 0.15 + 0.12 * normal.y;
    float shine = pow(saturate(dot(normal, normalize(lamp + eye))), 48.0) * (solid_set.taken > 0.5 ? 0.2 : 0.6), rim = pow(1.0 - saturate(dot(normal, eye)), 3.0);
    float3 color = base * max(lit, 0.05) + own + shine + paint(0.7, i.hue + 0.12, solid_set.colour) * rim * 0.45;

    // Clear bodies let what is behind them through; 0 is light that covers nothing.
    float cover_now = 1.0;
    float3 glare = 0.0;
    int made = stuff.made;
    if (made == MADE_HOLOGRAM) {
        float scan = 0.6 + 0.4 * sin(i.position.y * solid_set.pixel * 1.1 + view.phase * 2.0 * PI), edge_on = pow(1.0 - saturate(dot(normal, eye)), 1.6);
        color = ((base + own) * (0.12 + 0.5 * view.glow) + paint(min(solid_set.light + 0.1, 1.0), i.hue, solid_set.colour) * edge_on * 1.3) * scan * (1.0 - view.clear * 0.8);
        cover_now = 0.0;
    } else if (made > 0 || view.lamp_count > 0.5) {
        color = lit_body(stuff, base, -i.eye, normal, eye, i.hue, glare);
        if (made == 0) glare += own;
        glare += shines;
        cover_now = (1.0 - view.clear) * alpha;
        if (made == MADE_GLASS) cover_now = saturate(cover_now * 0.3 + 0.7 * pow(1.0 - saturate(dot(normal, eye)), 3.0));
        color = color * cover_now + glare;
    }

    // How far the nearest edge is, in points.
    float3 high = solid_set.pixel / max(fwidth(i.across), 1e-5), far = i.across * high; // `high` is its triangle
    far = lerp(1e4, far, i.shows);
    float d = min(far.x, min(far.y, far.z)), width = max(solid_set.lines, 0.0) * clamp(4.0 / max(i.depth, 0.5), 0.35, 2.0);
    float lines = width <= 0.0 ? 0.0 : saturate(width * 0.5 + 0.5 - d) + 0.3 * exp(-d / (width * 1.6));
    // Where edges lie closer than they are thick there would be nothing else.
    lines *= saturate(min(high.x, min(high.y, high.z)) / max(width * 5.0, 1.0));
    float3 glow = paint(min(solid_set.light + 0.12, 1.0), i.hue, solid_set.colour) * lines * 1.8;
    float haze = exp(-view.fog * max(i.depth - view.fog_from, 0.0));
    int look = int(solid_set.look);
    if (look == LINES_LOOK) return float4((glow + own) * haze, 0.0);
    if (look == BOTH_LOOK) color = color * (solid_set.taken > 0.5 || made > 0 ? 0.9 : 0.22) + glow;
    return float4(color * haze, cover_now);
}

float2 bends(float z, float much) { return much * float2(sin(z * 0.31) + 0.5 * sin(z * 0.17 + 1.0), cos(z * 0.27) + 0.5 * sin(z * 0.13)); }

// From the middle to the wall in this direction, as a share of the way: 1 on it.
float wall_at(float2 q, float sides) {
    if (sides < 3.0) return length(q);
    float turn = 2.0 * PI / sides, a = atan2(q.x, q.y);
    a -= turn * (floor(a / turn) + 0.5);
    return length(q) * cos(a) / cos(turn * 0.5);
}

// A line of `width` at every whole number, as much of it as a pixel this large catches.
float line_at(float x, float width, float pixel) {
    float d = abs(frac(x + 0.5) - 0.5), reach = 0.5 * width + 0.5 * pixel;
    return saturate((reach - d) / max(pixel, 1e-4)) * min(width / max(pixel, 1e-4), 1.0) + 0.25 * exp(-d / max(width, 0.004)) * exp(-pixel * 3.0);
}

float4 tunnel_fragment(Screen i) : SV_Target {
    float2 p = float2(i.uv.x * 2.0 - 1.0, 1.0 - i.uv.y * 2.0) * float2(16.0 / 9.0, 1.0);
    float roll = way.turn * 2.0 * PI;
    p = float2(p.x * cos(roll) - p.y * sin(roll), p.x * sin(roll) + p.y * cos(roll));
    // Flying down the middle, looking a little ahead.
    float start = way.travel * 2.0, sides = floor(way.sides);
    float2 now = bends(start, way.bend), ahead = bends(start + 1.6, way.bend);
    float3 look = normalize(float3(ahead - now, 1.6)), right = normalize(cross(float3(0.0, 1.0, 0.0), look)), up = cross(look, right);
    float3 ray = normalize(look * 1.1 + right * p.x + up * p.y);
    float t = 0.0;
    float2 q = 0.0;
    float z = 0.0; // from the camera, so far down the way numbers stay exact
    [loop] for (int n = 0; n < 56; n++) {
        z = ray.z * t;
        q = now + ray.xy * t - bends(start + z, way.bend);
        float room = 1.0 - wall_at(q, sides);
        if (room < 0.002 || t > 40.0) break;
        t += max(room * 0.75, 0.004);
    }
    float haze = exp(-t * 0.11), pixel = t * 0.0011;
    float angle = atan2(q.x, q.y) / (2.0 * PI) + way.twist * z * 0.08 + way.twist * start * 0.08, along = start + z;
    float slant = max(abs(ray.z) / max(length(ray.xy), 0.05), 1.0);
    float rings = way.rings <= 0.0 ? 0.0 : line_at(along * way.rings, way.lines * way.rings, pixel * slant * way.rings);
    float lanes = floor(way.lanes), stripes = lanes < 1.0 ? 0.0 : line_at(angle * lanes, way.lines * lanes / (2.0 * PI), pixel * lanes / (2.0 * PI));
    float hue = tunnel_set.hue + tunnel_set.rainbow * sin(along * 0.35);
    float3 color = paint(tunnel_set.light, hue, tunnel_set.colour) * (rings + stripes) * 1.6 + paint(tunnel_set.light * 0.35, hue + 0.06, tunnel_set.colour) * 0.28;
    if (tunnel_set.taken > 0.5) {
        // Four times around, as wide as it is high there.
        float4 c = source.SampleLevel(tiled, float2(angle * 4.0, along * 1.13), 0);
        color = color * (1.0 - c.a) + c.rgb;
    }
    return float4(color * haze, 1.0);
}
