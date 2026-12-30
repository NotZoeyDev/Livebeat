R"msl(
#include <metal_stdlib>
using namespace metal;

struct Shape {
    packed_float2 at;
    packed_float2 size;
    float turned, rounded, stroke, glowing;
    packed_float4 color;
    float detail, inner, light;
    uint kind;
};
enum Kind : uint { DISC, BOX, POLYGON, STAR, ARC, GLYPH, PICTURE };

struct ShapeVertex {
    float4 position [[position]];
    float2 local;
    uint id [[flat]];
};

constant float2 HALF_CANVAS = float2(960.0, 540.0);
constant float PI = 3.14159265;

// How much shows at `x` across a letter or picture, as `Shape.wiped` in stage/shapes.blood packs it: what `detail` has
// after the point hides the right side when under a half, or else the left. `soft` is a pixel.
static float wiped(float detail, float x, float soft) {
    const float cut = fract(detail);
    if (cut == 0.0) return 1.0;
    return saturate((cut < 0.5 ? 1.0 - cut * 2.0 - x : x - cut * 2.0 + 1.0) / soft + 0.5);
}

static ShapeVertex place(const device Shape &s, float2 local, uint id) {
    float c = cos(s.turned), n = sin(s.turned);
    float2 world = float2(s.at) + float2(local.x * c - local.y * n, local.x * n + local.y * c);
    return {float4(world / HALF_CANVAS, 0.0, 1.0), local, id};
}

vertex ShapeVertex shape_vertex(uint v [[vertex_id]], uint i [[instance_id]], const device Shape *shapes [[buffer(0)]]) {
    const device Shape &s = shapes[i];
    float2 corner = float2(v & 1, v >> 1) * 2.0 - 1.0;
    return place(s, corner * (float2(s.size) + s.stroke * 0.5 + s.glowing + 1.0), i);
}

// A hollow band around the edge of an outlined shape. Large outlines are mostly empty inside, and
// skipping that empty middle is the biggest saving there is. SEGMENTS + 1 pairs of vertices.
constant uint SEGMENTS = 48;
vertex ShapeVertex band_vertex(uint v [[vertex_id]], uint i [[instance_id]], const device Shape *shapes [[buffer(0)]]) {
    const device Shape &s = shapes[i];
    float reach = s.stroke * 0.5 + s.glowing + 1.0;
    float inside = s.size[0];
    if (s.kind == POLYGON) inside *= cos(PI / s.detail);
    if (s.kind == STAR) inside *= s.inner * cos(PI / s.detail);
    inside = max(inside - reach, 0.0);
    // An arc only needs the angles it covers, plus its round ends.
    float span = s.kind == ARC ? min(s.detail + 1.6 * reach / max(inside, 1.0), PI) : PI;
    float a = (float(v >> 1) / float(SEGMENTS) * 2.0 - 1.0) * span;
    // The outer edge is a polygon itself, pushed out so its flats still clear the shape.
    float r = (v & 1) ? (s.size[0] + reach) / cos(span / float(SEGMENTS)) : inside;
    return place(s, float2(cos(a), sin(a)) * r, i);
}

// Folds the plane onto one side, with a corner straight up.
static float polygon_distance(float2 p, float radius, float sides) {
    float step = 2.0 * PI / sides;
    float a = atan2(p.x, p.y);
    a -= step * (floor(a / step) + 0.5);
    float2 q = length(p) * float2(abs(sin(a)), cos(a)) - radius * float2(sin(step * 0.5), cos(step * 0.5));
    return q.x > 0.0 ? length(q) : q.y;
}

static float star_distance(float2 p, float radius, float points, float inner) {
    float step = PI / points;
    float a = abs(fract(atan2(p.x, p.y) / (2.0 * step) + 0.5) - 0.5) * 2.0 * step;
    float2 q = length(p) * float2(sin(a), cos(a));
    float2 tip = float2(0.0, radius);
    float2 notch = radius * inner * float2(sin(step), cos(step));
    float2 side = notch - tip, d = q - tip;
    float2 nearest = d - side * saturate(dot(d, side) / dot(side, side));
    return length(nearest) * sign(side.x * d.y - side.y * d.x);
}

static float arc_distance(float2 p, float radius, float half_sweep, float half_width) {
    float2 q = float2(p.x, abs(p.y));
    float2 end = float2(cos(half_sweep), sin(half_sweep));
    float along = q.x * end.y - q.y * end.x; // negative past the end
    return (along > 0.0 || half_sweep >= PI ? abs(length(q) - radius) : length(q - end * radius)) - half_width;
}

constant uint SLOTS = 120; // VIZ_SLOTS

fragment half4 shape_fragment(ShapeVertex in [[stage_in]], const device Shape *shapes [[buffer(0)]],
                              texture2d<half> letters [[texture(0)]], array<texture2d<half>, SLOTS> pictures [[texture(1)]]) {
    constexpr sampler smooth(filter::linear, mip_filter::linear, address::clamp_to_zero);
    const device Shape &s = shapes[in.id];
    float2 p = in.local, size = s.size;
    const float2 across = dfdx(p), down = dfdy(p); // asked for here as they must not depend on the kind
    const float pixel = max(length(across), 1e-3); // in points
    half4 color = half4(float4(s.color));
    half cover;
    if (s.kind == PICTURE) {
        float2 uv = float2(p.x, -p.y) / size * 0.5 + 0.5;
        const uint bits = uint(s.inner);
        // Only one part of the picture, as `Shape.part` in stage/shapes.blood packs it.
        float2 parts = float2((bits >> 2) & 31, (bits >> 7) & 31) + 1.0;
        float shows = wiped(s.detail, uv.x, pixel * 0.5 / size.x);
        if (bits >= 4) {
            // Parts side by side share their edge to the pixel, or there would be seams; turned ones have a soft edge.
            // The hair more gives a pixel with the cut right through its middle to one of the two.
            float2 q = abs(p) - size, at = uv + 0.0005 / size;
            if (s.turned == 0.0) shows *= at.x >= 0.0 && at.x < 1.0 && at.y >= 0.0 && at.y < 1.0 ? 1.0 : 0.0;
            else shows *= saturate(0.5 - max(q.x, q.y) / pixel);
            uv = (float2((bits >> 12) & 31, (bits >> 17) & 31) + uv) / parts;
        }
        if (bits & 1) uv.x = 1.0 - uv.x; // mirrored
        if (bits & 2) uv.y = 1.0 - uv.y; // upside down
        // Premultiplied already, and light in it that covers nothing must stay that way.
        float2 share = 0.5 / (size * parts);
        half4 texel = pictures[min(uint(s.detail), SLOTS - 1)].sample(smooth, uv, gradient2d(across * share, down * share));
        return half4(texel.rgb * color.rgb, texel.a * half(1.0 - s.light)) * color.a * half(shows);
    }
    if (s.kind == GLYPH) {
        float2 uv = float2(p.x, -p.y) / size * 0.5 + 0.5;
        const float shows = wiped(s.detail, uv.x, pixel * 0.5 / size.x);
        // 94 printable characters in one row, each in the middle half of its cell.
        uv.x = (saturate(uv.x) * 0.5 + 0.25 + floor(s.detail) - 33.0) / 94.0;
        cover = letters.sample(smooth, uv).r * half(shows);
    } else {
        float d;
        switch (s.kind) {
            case DISC: d = length(p) - size.x; break;
            case BOX: {
                float2 q = abs(p) - size + s.rounded;
                d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - s.rounded;
                break;
            }
            case POLYGON: d = polygon_distance(p, size.x - s.rounded, s.detail) - s.rounded; break;
            case STAR: d = star_distance(p, size.x, s.detail, s.inner); break;
            default: d = arc_distance(p, size.x, s.detail, s.stroke * 0.5); break;
        }
        if (s.stroke > 0.0 && s.kind != ARC) d = abs(d) - s.stroke * 0.5;
        cover = half(saturate(0.5 - d / pixel)); // sharp to the pixel at any size of the output
        if (s.glowing > 0.0) {
            half halo = half(saturate(1.0 - max(d, 0.0) / s.glowing));
            // Where another line goes on, as `join_lines` in sketch.blood says, its own glow takes over.
            float own = 1.0;
            if (s.kind == BOX && s.inner > 0.0) {
                const uint goes_on = uint(s.inner);
                const float2 past = float2(-p.x, p.x) - (size.x - s.rounded);
                // Softer further out, where a bend leaves a gap between the two.
                const float soft = pixel + abs(p.y) * 0.6;
                if (goes_on & 1) own *= saturate(0.5 - past.x / soft);
                if (goes_on & 2) own *= saturate(0.5 - past.y / soft);
            }
            cover = max(cover, halo * halo * halo * 0.55h * half(own));
        }
    }
    cover *= color.a;
    return half4(color.rgb * cover, cover * half(1.0 - s.light));
}

struct Screen {
    float4 position [[position]];
    float2 uv;
};
vertex Screen screen_vertex(uint v [[vertex_id]]) {
    float2 p = float2(v == 1 ? 3.0 : -1.0, v == 2 ? 3.0 : -1.0);
    return {float4(p, 0.0, 1.0), float2(p.x, -p.y) * 0.5 + 0.5};
}

struct Settings { float a, b, c, d, e, f, g, h; };

constexpr sampler edge(filter::linear, address::clamp_to_edge);

// Lays the new picture over what is left of the last result. Added light takes the brighter of
// the two rather than their sum: summing would make a still shape glow 1 / (1 - amount) times too
// bright, and white out everything with trails. a: amount, b: zoom, c: turn.
fragment half4 trail_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]],
                              texture2d<half> source [[texture(0)]], texture2d<half> last [[texture(1)]]) {
    float2 p = (in.uv - 0.5) * HALF_CANVAS * 2.0 / set.b;
    float c = cos(set.c), s = sin(set.c);
    p = float2(p.x * c - p.y * s, p.x * s + p.y * c);
    // Subtracting a hair as well lets old light reach nothing instead of leaving a grey ghost.
    half4 old = max(last.sample(edge, p / (HALF_CANVAS * 2.0) + 0.5) * half(set.a) - 0.0008h, 0.0h);
    half4 fresh = source.read(uint2(in.position.xy));
    half peak = max(max(fresh.r, fresh.g), max(fresh.b, 0.0001h));
    half added = saturate(1.0h - fresh.a / peak); // 1 for added light, 0 for something that covers
    half3 base = old.rgb * (1.0h - fresh.a);
    return half4(base + max(fresh.rgb - base * added, 0.0h), fresh.a + old.a * (1.0h - fresh.a));
}

static half4 smooth_sample(texture2d<half> t, float2 uv) {
    // A cubic spline out of four bilinear reads, or the small pictures would show as blocks.
    float2 size = float2(t.get_width(), t.get_height()), at = uv * size - 0.5, f = fract(at);
    at -= f;
    float2 w0 = (1.0 - f) * (1.0 - f) * (1.0 - f) / 6.0, w1 = (4.0 - 6.0 * f * f + 3.0 * f * f * f) / 6.0;
    float2 w3 = f * f * f / 6.0, w2 = 1.0 - w0 - w1 - w3;
    float2 g0 = w0 + w1, g1 = w2 + w3;
    float2 h0 = (at - 0.5 + w1 / g0) / size, h1 = (at + 1.5 + w3 / g1) / size;
    return (t.sample(edge, h0) * half(g0.x) + t.sample(edge, float2(h1.x, h0.y)) * half(g1.x)) * half(g0.y)
         + (t.sample(edge, float2(h0.x, h1.y)) * half(g0.x) + t.sample(edge, h1) * half(g1.x)) * half(g1.y);
}

// a: strength.
fragment half4 glow_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], texture2d<half> source [[texture(0)]],
                             texture2d<half> b1 [[texture(1)]], texture2d<half> b2 [[texture(2)]],
                             texture2d<half> b3 [[texture(3)]], texture2d<half> b4 [[texture(4)]]) {
    half4 c = source.read(uint2(in.position.xy));
    half3 bloom = smooth_sample(b1, in.uv).rgb * 0.20h + smooth_sample(b2, in.uv).rgb * 0.25h
                + smooth_sample(b3, in.uv).rgb * 0.30h + smooth_sample(b4, in.uv).rgb * 0.35h;
    return half4(c.rgb + bloom * half(set.a), c.a);
}

// a: strength.
fragment half4 vignette_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], texture2d<half> source [[texture(0)]]) {
    half4 c = source.read(uint2(in.position.xy));
    float2 p = (in.uv - 0.5) * HALF_CANVAS * 2.0;
    return half4(c.rgb * half(1.0 - set.a * smoothstep(380.0, 1150.0, length(p))), c.a);
}

// Keeps the source where the mask is bright. a: 1 turns the mask inside out.
fragment half4 mask_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]],
                             texture2d<half> source [[texture(0)]], texture2d<half> mask [[texture(1)]]) {
    half3 m = saturate(mask.read(uint2(in.position.xy)).rgb);
    half bright = (max(max(m.r, m.g), m.b) + min(min(m.r, m.g), m.b)) * 0.5h;
    return source.read(uint2(in.position.xy)) * mix(bright, 1.0h - bright, half(set.a));
}

// How much of what is below a picture hides, for blending: light that covers nothing counts too.
static half coverage(half4 c) { return max(c.a, saturate(max(max(c.r, c.g), c.b))); }

// a: which way, b: how much of the front.
fragment half4 blend_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]],
                              texture2d<half> back [[texture(0)]], texture2d<half> front [[texture(1)]]) {
    half4 b = back.read(uint2(in.position.xy)), f = front.read(uint2(in.position.xy)) * half(set.b);
    half cb = coverage(b), cf = coverage(f);
    half3 rest = b.rgb * (1.0h - cf) + f.rgb * (1.0h - cb), c;
    switch (int(set.a)) {
        case 0: c = b.rgb + f.rgb; break;                                             // add
        case 1: c = b.rgb + f.rgb * (1.0h - saturate(b.rgb)); break;                  // screen
        case 2: c = max(b.rgb, f.rgb); break;                                         // lighten
        case 3: c = rest + b.rgb * f.rgb; break;                                      // multiply
        case 4: c = rest + min(b.rgb * cf, f.rgb * cb); break;                        // darken
        case 5: {                                                                     // overlay
            half3 bs = saturate(b.rgb), fs = saturate(f.rgb);
            c = rest + select(cb * cf - 2.0h * (cb - bs) * (cf - fs), 2.0h * bs * fs, 2.0h * bs <= cb);
            break;
        }
        case 6: c = rest + abs(b.rgb * cf - f.rgb * cb); break;                       // difference
        default: c = f.rgb + b.rgb * (1.0h - f.a); break;                             // cover
    }
    return half4(max(c, 0.0h), b.a + f.a * (1.0h - b.a));
}

// Even steps in these three look like even steps to the eye: lightness, green to red, blue to yellow.
static float3 to_oklab(float3 c) {
    float3 lms = float3x3(float3(0.4122214708, 0.2119034982, 0.0883024619), float3(0.5363325363, 0.6806995451, 0.2817188376),
                          float3(0.0514459929, 0.1073969566, 0.6299787005)) * c;
    lms = pow(max(lms, 0.0), 1.0 / 3.0);
    return float3x3(float3(0.2104542553, 1.9779984951, 0.0259040371), float3(0.7936177850, -2.4285922050, 0.7827717662),
                    float3(-0.0040720468, 0.4505937099, -0.8086757660)) * lms;
}
static float3 from_oklab(float3 c) {
    float3 lms = float3x3(float3(1.0), float3(0.3963377774, -0.1055613458, -0.0894841775), float3(0.2158037573, -0.0638541728, -1.2914855480)) * c;
    lms = lms * lms * lms;
    return float3x3(float3(4.0767416621, -1.2684380046, -0.0041960863), float3(-3.3077115913, 2.6097574011, -0.7034186147),
                    float3(0.2309699292, -0.3413193965, 1.7076147010)) * lms;
}

// a: hue in turns, b: saturation, c: brightness, d: contrast, e: invert.
fragment half4 colour_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], texture2d<half> source [[texture(0)]]) {
    float4 c = float4(source.read(uint2(in.position.xy)));
    float3 lab = to_oklab(c.rgb);
    float s = sin(set.a * 2.0 * PI), k = cos(set.a * 2.0 * PI);
    lab.yz = float2(lab.y * k - lab.z * s, lab.y * s + lab.z * k) * set.b;
    lab.x = max((lab.x - 0.5) * set.d + 0.5, 0.0) * smoothstep(0.0, 0.02, lab.x);
    float3 out = max(from_oklab(lab), 0.0) * set.c;
    // The negative is of the whole picture, so what was empty turns white.
    return half4(mix(half4(half3(out), half(c.a)), half4(1.0h - saturate(half3(out)), 1.0h), half(set.e)));
}

constexpr sampler folded(filter::linear, address::mirrored_repeat);

// a: slices, b: turn, c: zoom, d: turn of the picture inside.
fragment half4 kaleidoscope_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], texture2d<half> source [[texture(0)]]) {
    float2 p = (in.uv - 0.5) * HALF_CANVAS * 2.0 / set.c;
    float slice = 2.0 * PI / max(floor(set.a), 1.0);
    float a = atan2(p.y, p.x) - set.b;
    a = abs(a - slice * floor(a / slice) - slice * 0.5) + set.d;
    return source.sample(folded, float2(cos(a), sin(a)) * length(p) / (HALF_CANVAS * 2.0) + 0.5);
}

static float speckle(float2 at, uint seed) {
    uint h = (uint(at.x) * 0x9E3779B1u) ^ (uint(at.y) * 0x85EBCA77u) ^ (seed * 0xC2B2AE3Du);
    h = (h ^ (h >> 15)) * 0x2C1B3C6Du;
    h = (h ^ (h >> 12)) * 0x297A2D39u;
    return float((h ^ (h >> 15)) & 0xFFFFFF) / 16777216.0;
}

// a: amount, b: soft, zoom or spin.
fragment half4 blur_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], array<texture2d<half>, 7> sizes [[texture(0)]]) {
    if (set.b < 0.5) {
        float level = set.a * 6.0;
        uint low = min(uint(level), 5u);
        half4 near = low == 0 ? sizes[0].read(uint2(in.position.xy)) : smooth_sample(sizes[low], in.uv);
        return mix(near, smooth_sample(sizes[low + 1], in.uv), half(level - float(low)));
    }
    enum { TAPS = 28 };
    float2 p = (in.uv - 0.5) * HALF_CANVAS * 2.0;
    float jitter = speckle(in.position.xy, 0);
    half4 sum = 0.0h;
    for (int i = 0; i < TAPS; i++) {
        float t = (float(i) + jitter) / float(TAPS) - 0.5;
        float a = set.b > 1.5 ? t * set.a * 0.8 : 0.0, k = set.b > 1.5 ? 1.0 : 1.0 + t * set.a * 0.7;
        float2 q = float2(p.x * cos(a) - p.y * sin(a), p.x * sin(a) + p.y * cos(a)) * k;
        sum += sizes[0].sample(edge, q / (HALF_CANVAS * 2.0) + 0.5);
    }
    return sum / half(TAPS);
}

// a: points apart, b: direction, c: 1 grows from the centre instead.
fragment half4 split_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], texture2d<half> source [[texture(0)]]) {
    float2 off = set.a * (set.c > 0.5 ? (in.uv - 0.5) * 2.0 : float2(cos(set.b), -sin(set.b))) / (HALF_CANVAS * 2.0);
    half4 r = source.sample(edge, in.uv - off), g = source.read(uint2(in.position.xy)), b = source.sample(edge, in.uv + off);
    return half4(r.r, g.g, b.b, max(max(r.a, g.a), b.a));
}

// a: which side is kept: left, right, top, bottom, or a quarter for all four.
fragment half4 mirror_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], texture2d<half> source [[texture(0)]]) {
    float2 uv = in.uv, near = min(uv, 1.0 - uv);
    switch (int(set.a)) {
        case 0: uv.x = near.x; break;
        case 1: uv.x = 1.0 - near.x; break;
        case 2: uv.y = near.y; break;
        case 3: uv.y = 1.0 - near.y; break;
        default: uv = near; break;
    }
    return source.sample(edge, uv);
}

// a: amount, b: slices, c: seed.
fragment half4 glitch_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], texture2d<half> source [[texture(0)]]) {
    uint seed = uint(set.c);
    // Slices of uneven height, so it does not look like a grid.
    float row = floor(in.uv.y * set.b + 1.5 * sin(in.uv.y * 9.0 + float(seed)));
    float torn = step(speckle(float2(row + 64.0, 1.0), seed), set.a * 0.75);
    float shift = (speckle(float2(row + 64.0, 2.0), seed) - 0.5) * 0.35 * set.a * torn;
    float apart = (0.002 + 0.012 * torn) * set.a;
    float2 uv = float2(fract(in.uv.x + shift), in.uv.y);
    half4 r = source.sample(edge, uv + float2(apart, 0.0)), g = source.sample(edge, uv), b = source.sample(edge, uv - float2(apart, 0.0));
    return half4(r.r, g.g, b.b, max(max(r.a, g.a), b.a));
}

// a: hue, b: how far it runs, c: colour, d: light at the start, e: at the end, f: turn, g: move, h: 1 for rings.
fragment half4 gradient_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]]) {
    float2 p = (in.uv - 0.5) * HALF_CANVAS * 2.0, way = float2(cos(set.f), -sin(set.f));
    float t = set.h > 0.5 ? length(p) / length(HALF_CANVAS) : dot(p, way) / (2.0 * dot(HALF_CANVAS, abs(way))) + 0.5;
    // There and back again, so it can move forever without a seam.
    t = 1.0 - abs(fract((t + set.g) * 0.5) * 2.0 - 1.0);
    float hue = (set.a + set.b * t) * 2.0 * PI;
    return half4(half3(max(from_oklab(float3(mix(set.d, set.e, t), cos(hue) * set.c, sin(hue) * set.c)), 0.0)), 1.0h);
}

// --- More effects ---

// How bright a colour looks, from 0 to 1.
static float seen(half4 c) { return sqrt(float(saturate(max(max(c.r, c.g), c.b)))); }
// Points from the centre, and back.
static float2 points(float2 uv) { return (uv - 0.5) * HALF_CANVAS * 2.0; }
static float2 texels(float2 p) { return p / (HALF_CANVAS * 2.0) + 0.5; }
static float2 turned(float2 p, float angle) { return float2(p.x * cos(angle) - p.y * sin(angle), p.x * sin(angle) + p.y * cos(angle)); }

typedef array<texture2d<half>, 7> Sizes; // the picture, and smaller copies, each half the one before

// The mean colour of a square around `at`: four reads of the copy whose pixels are about a quarter of it.
// `run_pass` makes the copies this needs.
static half4 mean(Sizes sizes, float2 at, float size) {
    uint copy = uint(clamp(floor(log2(size * 0.25)), 0.0, 6.0));
    float4 near = size * float4(-0.25, -0.25, 0.25, 0.25);
    return 0.25h * (sizes[copy].sample(edge, texels(at + near.xy)) + sizes[copy].sample(edge, texels(at + near.zy))
                  + sizes[copy].sample(edge, texels(at + near.xw)) + sizes[copy].sample(edge, texels(at + near.zw)));
}

// a: size, b: gap, h: 1 for hexagons.
fragment half4 pixelate_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], Sizes sizes [[texture(0)]]) {
    float size = max(set.a, 1.0), away;
    float2 p = points(in.uv), at;
    if (set.h > 0.5) {
        // Two grids of rectangles; the nearer centre is the hexagon's.
        float2 cell = float2(1.0, 1.7320508) * size, one = (floor(p / cell) + 0.5) * cell, other = floor(p / cell + 0.5) * cell;
        at = distance_squared(p, one) < distance_squared(p, other) ? one : other;
        float2 q = abs(p - at);
        away = max(q.x, q.x * 0.5 + q.y * 0.8660254);
    } else {
        at = (floor(p / size) + 0.5) * size;
        float2 q = abs(p - at);
        away = max(q.x, q.y);
    }
    half4 c = mean(sizes, at, size);
    if (set.b > 0.0) c.rgb *= half(saturate(size * 0.5 * (1.0 - set.b) - away + 0.5));
    return c;
}

// a: size, b: turn, c: weight, h: dots, lines or squares.
fragment half4 halftone_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], Sizes sizes [[texture(0)]]) {
    float2 p = turned(points(in.uv), set.b), cell = (floor(p / set.a) + 0.5) * set.a, q = p - cell;
    // Lines run on without steps.
    if (set.h == 1.0) cell.x = p.x;
    half4 c = mean(sizes, turned(cell, -set.b), set.a);
    float peak = float(max(max(c.r, c.g), c.b)), tone = seen(c) * set.c * set.a;
    float d = set.h == 0.0 ? length(q) - tone * 0.64 : set.h == 1.0 ? abs(q.y) - tone * 0.5 : max(abs(q.x), abs(q.y)) - tone * 0.5;
    // The size says how bright it is, so the ink is always full.
    return half4(c.rgb / half(max(peak, 1e-3)) * half(max(peak, 1.0) * saturate(0.5 - d) * smoothstep(0.0, 0.06, tone / set.a)), c.a);
}

// From empty to full, five rows of five each.
constant uint LETTERS[] = {0, 4194304, 131200, 14336, 145536, 332096, 4539716, 18157905, 15255086, 11512810, 15396526, 33222335};

// a: size, b: how much darker dark ones are.
fragment half4 ascii_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], Sizes sizes [[texture(0)]]) {
    float size = floor(set.a);
    float2 p = in.uv * HALF_CANVAS * 2.0, cell = floor(p / size);
    half4 c = mean(sizes, (cell + 0.5) * size - HALF_CANVAS, size);
    float peak = float(max(max(c.r, c.g), c.b)), tone = seen(c);
    uint2 dot = uint2((p / size - cell) * 6.0);
    uint letter = LETTERS[min(uint(tone * 12.0), 12u - 1)];
    bool on = all(dot < 5u) && (letter >> (dot.y * 5 + dot.x) & 1u);
    return half4(on ? c.rgb / half(max(peak, 1e-3)) * half(max(peak, 1.0) * mix(1.0, tone, set.b)) : 0.0h, c.a);
}

// a: brightness, b: width, c: how much of the drawing stays.
fragment half4 edges_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], texture2d<half> source [[texture(0)]]) {
    float2 step = set.b * 0.5 / (HALF_CANVAS * 2.0);
    half4 c = source.read(uint2(in.position.xy));
    half3 near[8];
    const float2 around[8] = {{-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0}, {-1, 1}, {0, 1}, {1, 1}};
    half3 light = 0.0h;
    for (int i = 0; i < 8; i++) {
        half3 n = source.sample(edge, in.uv + around[i] * step).rgb;
        light = max(light, n);
        near[i] = sqrt(saturate(n));
    }
    half3 x = near[2] + 2.0h * near[4] + near[7] - near[0] - 2.0h * near[3] - near[5];
    half3 y = near[5] + 2.0h * near[6] + near[7] - near[0] - 2.0h * near[1] - near[2];
    float strength = smoothstep(0.10, 1.0, sqrt(float(dot(x, x) + dot(y, y))));
    // The line has the colour of its bright side.
    half3 line = light / max(max(max(light.r, light.g), light.b), 1e-3h) * half(strength * set.a);
    return half4(c.rgb * half(set.c) + line, c.a * half(set.c));
}

// a: levels, b: softness.
fragment half4 posterize_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], texture2d<half> source [[texture(0)]]) {
    half4 c = source.read(uint2(in.position.xy));
    float levels = floor(set.a);
    float3 t = sqrt(max(float3(c.rgb), 0.0)) * levels, base = floor(t), part = t - base;
    float3 out = (base + smoothstep(0.5 - set.b * 0.5, 0.5 + set.b * 0.5 + 1e-3, part)) / levels;
    return half4(half3(out * out), c.a);
}

// a: hue, b: how far it runs, c: colour, d: repeats, e: move, f: amount.
fragment half4 recolour_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], texture2d<half> source [[texture(0)]]) {
    half4 c = source.read(uint2(in.position.xy));
    float light = pow(max(float(max(max(c.r, c.g), c.b)), 0.0), 1.0 / 3.0);
    float t = 1.0 - abs(fract((light * set.d + set.e) * 0.5) * 2.0 - 1.0), hue = (set.a + set.b * t) * 2.0 * PI;
    // Black and white have no colour.
    float vivid = set.c * 0.32 * smoothstep(0.0, 0.35, light) * (1.0 - 0.6 * smoothstep(0.8, 1.2, light));
    float3 out = max(from_oklab(float3(light * 0.92, cos(hue) * vivid, sin(hue) * vivid)), 0.0);
    return half4(mix(c.rgb, half3(out), half(set.f)), c.a);
}

// a: amount, b: how many waves, c: where they are, h: waves, ripples, swirl, bulge or melt.
fragment half4 warp_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], texture2d<half> source [[texture(0)]]) {
    float2 p = points(in.uv);
    float r = length(p), close = PI * set.b / HALF_CANVAS.y;
    switch (int(set.h)) {
        case 0: p += set.a * 120.0 * float2(sin(p.y * close + set.c), sin(p.x * close * 0.7 + set.c + 1.3)); break;
        case 1: p += p / max(r, 1.0) * set.a * 120.0 * sin(r * close - set.c) * smoothstep(0.0, 80.0, r); break;
        case 2: { float k = saturate(1.0 - r / 1000.0); p = turned(p, set.a * 2.0 * PI * k * k); break; }
        case 3: { float k = saturate(1.0 - r / 800.0); p *= max(1.0 - set.a * k * k * (3.0 - 2.0 * k), 0.02); break; }
        default:
            for (int i = 1; i < 4; i++) {
                float n = float(i);
                p += set.a * 130.0 / n * float2(sin(p.y * close * n * 0.35 + set.c + n * 2.1), cos(p.x * close * n * 0.4 - set.c + n * 4.7));
            }
    }
    return source.sample(folded, texels(p));
}

// Another colour as far round the wheel as `by` says, and never brighter, or it would grow when it is fed back.
static float3 hue_moved(float3 c, float by) {
    float n = sin(by), m = cos(by);
    float3 grey = float3(dot(c, float3(1.0)) / 3.0);
    float3 made = max(grey + (c - grey) * m + (c.yzx - c.zxy) * (n * 0.57735), 0.0);
    return made * min(1.0, max3(c.r, c.g, c.b) / max(max3(made.r, made.g, made.b), 1e-4));
}

// One picture over another. Added light takes the brighter of the two, as in the trails.
static float4 laid_over(float4 old, float4 fresh) {
    float added = saturate(1.0 - fresh.a / max(max3(fresh.r, fresh.g, fresh.b), 0.0001));
    float3 base = old.rgb * (1.0 - fresh.a);
    return float4(base + max(fresh.rgb - base * added, 0.0), fresh.a + old.a * (1.0 - fresh.a));
}

// The picture fed back into itself. a: how much stays, b: zoom, c: turn, d, e: shift to the right and up, f: hue,
// g: how far the copies have come, h: 0 feeds back the last result, 1 lays copies of the picture into each other.
fragment half4 feedback_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]],
                                 texture2d<half> source [[texture(0)]], texture2d<half> last [[texture(1)]]) {
    float2 p = points(in.uv);
    float4 fresh = float4(source.read(uint2(in.position.xy)));
    if (set.h < 0.5) {
        float2 q = turned(p - float2(set.d, set.e), -set.c) / set.b;
        float4 old = float4(last.sample(folded, texels(q)));
        // A hair less as well, so old light reaches nothing instead of leaving a grey ghost.
        return half4(laid_over(max(float4(hue_moved(old.rgb, set.f), old.a) * set.a - 0.0008, 0.0), fresh));
    }
    float4 all = 0.0;
    // The smallest on top, or the largest would hide the others.
    for (int n = 0; n < 16; n++) {
        int k = set.b >= 1.0 ? n : 15 - n;
        float deep = float(k) - set.g, scale = pow(set.b, -deep);
        float shows = (k == 0 ? 1.0 - set.g : pow(max(set.a, 1e-4), deep)) * saturate(15.0 - deep);
        if (shows < 0.004) continue;
        float2 q = turned(p + float2(set.d, set.e) * deep, set.c * deep) / scale;
        float2 aside = 0.25 / scale;
        float4 c = 0.0;
        // Four places in every pixel, or small copies would flicker.
        for (int m = 0; m < 4; m++) {
            float2 r = q + aside * float2((m & 1) ? 1.0 : -1.0, (m & 2) ? 1.0 : -1.0);
            if (abs(r.x) < HALF_CANVAS.x && abs(r.y) < HALF_CANVAS.y) c += float4(source.sample(edge, texels(r))) * 0.25;
        }
        all = laid_over(all, float4(hue_moved(c.rgb, set.f * deep), c.a) * shows);
    }
    return half4(all);
}

// The light of `glass` is how high it is; the picture bends down its slopes. a: amount, b: softness.
fragment half4 displace_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]],
                                 texture2d<half> source [[texture(0)]], texture2d<half> glass [[texture(1)]]) {
    float2 slope = 0.0;
    for (int i = 0; i < 8; i++) {
        float angle = float(i) * PI / 4.0;
        float2 way = float2(cos(angle), sin(angle));
        slope += way * (seen(glass.sample(edge, in.uv + way * set.b / (HALF_CANVAS * 2.0))) + seen(glass.sample(edge, in.uv + way * set.b * 0.5 / (HALF_CANVAS * 2.0))));
    }
    return source.sample(folded, in.uv - slope * 0.125 * set.a / (HALF_CANVAS * 2.0));
}

// a: how many across, b: turn, c, d: shift to the right and up, h: plain, mirrored or bricks.
fragment half4 tiles_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], texture2d<half> source [[texture(0)]]) {
    half4 sum = 0.0h;
    // Small tiles leave pixels out, so each place reads a few.
    const float2 inside[4] = {{-0.125, -0.375}, {0.375, -0.125}, {0.125, 0.375}, {-0.375, 0.125}};
    for (int i = 0; i < 4; i++) {
        float2 p = turned(points(in.uv) + inside[i], set.b) / (HALF_CANVAS * 2.0) * set.a + 0.5 + float2(-set.c, set.d);
        if (set.h > 1.5) p.x += 0.5 * (floor(p.y) - 2.0 * floor(p.y * 0.5));
        sum += set.h == 1.0 ? source.sample(folded, p) : source.sample(edge, fract(p));
    }
    return sum * 0.25h;
}

// a: curve, b: lines, c: noise, d: bleeding.
fragment half4 tv_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], constant uint &frame [[buffer(1)]], texture2d<half> source [[texture(0)]]) {
    float2 p = in.uv * 2.0 - 1.0;
    p *= 1.0 + set.a * float2(0.10, 0.16) * p.yx * p.yx;
    float2 rim = smoothstep(1.0, 0.985, abs(p));
    float2 uv = p * 0.5 + 0.5;
    float row = floor(uv.y * 540.0);
    uv.x += (speckle(float2(row, 7.0), frame / 3) - 0.5) * 0.012 * set.c + (speckle(float2(floor(row / 45.0), 3.0), frame / 5) > 1.0 - set.c * 0.25 ? 0.03 * set.c : 0.0);
    half4 c = source.sample(edge, uv);
    // Colour runs to the right of what it belongs to; the light stays sharp.
    half3 run = 0.0h;
    for (int i = 0; i < 6; i++) run += source.sample(edge, uv - float2((float(i) + 0.5) * set.d * 0.0035, 0.0)).rgb;
    run /= 6.0h;
    half3 grey = half3(0.2126h, 0.7152h, 0.0722h);
    half3 out = max(run + dot(c.rgb, grey) - dot(run, grey), 0.0h);
    float2 at = in.uv * HALF_CANVAS * 2.0;
    out += half((speckle(floor(at / 2.0), frame) - 0.35) * 0.35 * set.c);
    out *= half((1.0 - set.b * 0.75 * (0.5 + 0.5 * cos(at.y * PI * 0.5))) * (1.0 + set.b * 0.45));
    out *= half(rim.x * rim.y * (1.0 - set.a * 0.45 * smoothstep(0.5, 1.5, length(p))));
    return half4(max(out, 0.0h), c.a);
}

// a: brightness, b: length, c, d: where they come from.
fragment half4 rays_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], array<texture2d<half>, 7> sizes [[texture(0)]]) {
    enum { STEPS = 24 };
    half4 c = sizes[0].read(uint2(in.position.xy));
    float2 way = texels(float2(set.c, -set.d)) - in.uv;
    float jitter = speckle(in.position.xy, 1);
    half3 sum = 0.0h;
    for (int i = 0; i < STEPS; i++) {
        float t = (float(i) + jitter) / float(STEPS);
        half3 light = sizes[2].sample(edge, in.uv + way * t * set.b).rgb;
        // Only what is bright shines, or everything would turn into fog.
        sum += max(light - 0.35h, 0.0h) * half((1.0 - t) * (1.0 - t));
    }
    return half4(c.rgb + sum * half(3.0 * set.a / float(STEPS)), c.a);
}

// a: how much goes, b: softness, c: hue, h: the dark, the bright or one colour.
fragment half4 cut_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], texture2d<half> source [[texture(0)]]) {
    half4 c = source.read(uint2(in.position.xy));
    float soft = set.b * 0.5 + 0.002, stays;
    if (set.h < 0.5) stays = smoothstep(set.a - soft, set.a + soft, seen(c) + 1e-3);
    else if (set.h < 1.5) stays = 1.0 - smoothstep(1.0 - set.a - soft, 1.0 - set.a + soft, seen(c));
    else {
        float3 lab = to_oklab(max(float3(c.rgb), 0.0));
        float apart = abs(fract(atan2(lab.z, lab.y) / (2.0 * PI) - set.c + 0.5) - 0.5) * 2.0;
        // Greys belong to no colour.
        stays = max(smoothstep(set.a * 0.5 - soft * 0.4, set.a * 0.5 + soft * 0.4, apart), 1.0 - smoothstep(0.10, 0.22, length(lab.yz) / max(lab.x, 0.05)));
    }
    return c * half(stays);
}

// --- Particles ---

// The twin of `Spark` in native/viz.h. `age` runs from 0 to 1; under 0 it waits to be born. `tint` has the
// colour it took from a drawing, and an alpha of 1 while it is alive.
struct Spark {
    float2 at, speed;
    float age, life;
    half4 tint;
};
struct StirSettings { float amount, speed, push, swirl, currents, fall, life, seconds; };
struct StirPlan { uint from, anew, frame; };
enum From : uint { CENTRE, RING, BOTTOM, EVERYWHERE, A_DRAWING };

static uint scramble(uint v) {
    v = v * 747796405u + 2891336453u;
    v = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
    return (v >> 22u) ^ v;
}
static float chance(thread uint &seed) {
    seed = scramble(seed);
    return float(seed >> 8) / 16777216.0;
}

// Slow eddies, a few drifting waves on top of each other. They gather particles into veils.
static float2 current(float2 p, float time) {
    p *= 0.0042;
    float2 flow = 0.0;
    float size = 1.0;
    for (int i = 0; i < 3; i++) {
        float2 q = p + float2(sin(p.y * 0.9 + time * 0.31 + float(i) * 2.1), cos(p.x * 1.1 - time * 0.27 + float(i) * 4.7));
        flow += size * float2(-cos(q.y + time * 0.23), cos(q.x - time * 0.19));
        p = float2(p.x * 1.62 - p.y * 1.18, p.x * 1.18 + p.y * 1.62) + 3.7;
        size *= 0.6;
    }
    return flow;
}

// Moves every particle of one node on by a frame.
kernel void stir(device Spark *sparks [[buffer(0)]], constant StirSettings &set [[buffer(1)]], constant StirPlan &plan [[buffer(2)]],
                 texture2d<half> drawing [[texture(0)]], uint id [[thread_position_in_grid]]) {
    Spark s = sparks[id];
    uint seed = scramble(id ^ scramble(plan.frame));
    float seconds = min(set.seconds, 0.1);
    // At first they come one by one rather than as a single wave.
    if (plan.anew) s = {0.0, 0.0, -chance(seed), 1.0, 0.0h};
    s.age += seconds / (max(set.life, 0.05) * s.life);
    if (s.age < 0.0) { sparks[id] = s; return; }

    bool waited = s.tint.a == 0.0h;
    bool gone = any(abs(s.at) > HALF_CANVAS + 140.0);
    if (waited || gone || s.age >= 1.0) {
        s.age = 0.0;
        s.tint.a = 0.0h;
        if (float(id) >= set.amount) { sparks[id] = s; return; }
        float turn = chance(seed) * 2.0 * PI, pace = mix(0.15, 1.0, chance(seed));
        float2 way = float2(cos(turn), sin(turn));
        switch (plan.from) {
            case CENTRE: s.at = way * 24.0 * sqrt(chance(seed)); break;
            case RING: s.at = way * (300.0 + 6.0 * chance(seed)); break;
            case BOTTOM:
                s.at = float2((chance(seed) * 2.0 - 1.0) * HALF_CANVAS.x, -HALF_CANVAS.y - 10.0);
                way = float2(way.x * 0.25, 1.0);
                break;
            case EVERYWHERE: s.at = (float2(chance(seed), chance(seed)) * 2.0 - 1.0) * HALF_CANVAS; break;
            default: {
                // Most places in a drawing are empty, so each tries a few and waits a frame when all were.
                bool found = false;
                uint2 size = uint2(drawing.get_width(), drawing.get_height());
                for (int i = 0; i < 16 && !found; i++) {
                    float2 uv = float2(chance(seed), chance(seed));
                    half3 c = drawing.read(min(uint2(uv * float2(size)), size - 1)).rgb;
                    float bright = max(max(c.r, c.g), c.b);
                    if (bright < 0.03 || chance(seed) > bright) continue;
                    s.at = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) * HALF_CANVAS;
                    s.tint.rgb = c / half(max(bright, 1.0));
                    found = true;
                }
                if (!found) { sparks[id] = s; return; }
            }
        }
        s.speed = way * pace * set.speed * (plan.from == A_DRAWING ? 60.0 : 500.0);
        s.life = mix(0.5, 1.5, chance(seed));
        s.tint.a = 1.0h;
    }

    float far = length(s.at);
    float2 out = far > 1.0 ? s.at / far : normalize(s.speed + float2(0.001, 0.0));
    // Some are lighter than others, or a push would move them all as one plate.
    float light = mix(0.3, 1.7, float(scramble(id) >> 8) / 16777216.0);
    float2 pull = out * set.push * 3200.0 * light / (1.0 + far / 600.0);
    pull += float2(-out.y, out.x) * set.swirl * 700.0 - out * abs(set.swirl) * 260.0;
    pull += current(s.at, float(plan.frame) / 60.0) * set.currents * 420.0;
    pull.y -= set.fall * 600.0;
    // What comes from a drawing holds its place for a while, so the drawing stays recognisable.
    if (plan.from == A_DRAWING) pull *= mix(0.06, 1.0, smoothstep(0.2, 0.7, s.age));
    s.speed = (s.speed + pull * seconds) * exp(-1.3 * seconds);
    s.at += s.speed * seconds;
    sparks[id] = s;
}

struct SparkVertex {
    float4 position [[position]];
    float2 local;
    float2 reach [[flat]]; // half the length of its streak, and its radius
    half3 color [[flat]];
};
struct SparkSettings { float size, hue, colour, light, taken; };

// A soft dot that light adds to, drawn out along its way when it is fast.
vertex SparkVertex spark_vertex(uint v [[vertex_id]], uint i [[instance_id]], const device Spark *sparks [[buffer(0)]], constant SparkSettings &set [[buffer(1)]]) {
    const device Spark &s = sparks[i];
    if (s.tint.a == 0.0h || s.age < 0.0) return {float4(0.0, 0.0, 0.0, 1.0), 0.0, 1.0, 0.0h};
    float own = float(scramble(i + 77u) >> 8) / 16777216.0;
    float wanted = set.size * 0.5 * mix(0.6, 1.6, own * own), radius = max(wanted, 1.0);
    float pace = length(s.speed), streak = pace * 0.011;
    float2 way = pace > 0.01 ? s.speed / pace : float2(1.0, 0.0);
    float2 local = (float2(v & 1, v >> 1) * 2.0 - 1.0) * float2(streak + radius, radius);
    float2 world = s.at + way * local.x + float2(-way.y, way.x) * local.y;
    float shown = smoothstep(0.0, 0.06, s.age) * (1.0 - smoothstep(0.45, 1.0, s.age));
    // Under a pixel it gets dimmer instead of smaller, and a streak spreads the same light out.
    shown *= (wanted / radius) * (wanted / radius) / (1.0 + 0.35 * streak / radius);
    // Most are faint and a few sparkle, and they change colour a little on their way.
    float rare = float(scramble(i + 991u) >> 8) / 16777216.0;
    shown *= 0.6 + 2.4 * pow(rare, 6.0);
    float hue = (set.hue + (own - 0.5) * 0.2 + s.age * 0.12) * 2.0 * PI;
    float3 color = set.taken > 0.5 ? float3(s.tint.rgb) * set.light * 2.4 : max(from_oklab(float3(set.light, cos(hue) * set.colour * 0.32, sin(hue) * set.colour * 0.32)), 0.0);
    return {float4(world / HALF_CANVAS, 0.0, 1.0), local, float2(streak, radius), half3(color * shown)};
}

fragment half4 spark_fragment(SparkVertex in [[stage_in]]) {
    float d = length(float2(max(abs(in.local.x) - in.reach.x, 0.0), in.local.y)) / in.reach.y;
    half soft = half(saturate(1.0 - d * d));
    return half4(in.color * soft * soft, 0.0h);
}

// Fills the picture from the corner a smaller one was drawn in. a, b: its share of the width and height.
fragment half4 stretch_fragment(Screen in [[stage_in]], constant float2 &used [[buffer(0)]], texture2d<half> source [[texture(0)]]) {
    float2 half_pixel = 0.5 / float2(source.get_width(), source.get_height());
    return source.sample(edge, min(in.uv * used, used - half_pixel));
}

// Upside down, pixel for pixel.
fragment half4 turn_fragment(Screen in [[stage_in]], texture2d<half> from [[texture(0)]]) {
    uint2 at = uint2(in.position.xy);
    return from.read(uint2(at.x, from.get_height() - 1 - at.y));
}

// As it is, at any size.
fragment half4 show_fragment(Screen in [[stage_in]], texture2d<half> from [[texture(0)]]) { return from.sample(edge, in.uv); }

fragment half4 shrink_fragment(Screen in [[stage_in]], texture2d<half> from [[texture(0)]]) {
    float2 t = 1.0 / float2(from.get_width(), from.get_height());
    half4 sum = from.sample(edge, in.uv + t * float2(-1.0, -1.0)) + from.sample(edge, in.uv + t * float2(1.0, -1.0))
              + from.sample(edge, in.uv + t * float2(-1.0, 1.0)) + from.sample(edge, in.uv + t * float2(1.0, 1.0));
    return min(sum * 0.25h, 16.0h);
}

static float3 to_srgb(float3 c) {
    return select(1.055 * pow(c, 1.0 / 2.4) - 0.055, c * 12.92, c <= 0.0031308);
}

// One scene on its way into another: `t` runs from 0, all of `from`, to 1, all of `to`.
static float3 change(int style, float t, float2 uv, uint frame, texture2d<half> from, float from_light, texture2d<half> to, float to_light) {
    #define FROM(at) (float3(from.sample(folded, at).rgb) * from_light)
    #define TO(at) (float3(to.sample(folded, at).rgb) * to_light)
    float eased = t * t * (3.0 - 2.0 * t), middle = 1.0 - abs(t * 2.0 - 1.0);
    switch (style) {
        case 2: return t < 0.5 ? FROM(uv) * (1.0 - t * 2.0) : TO(uv) * (t * 2.0 - 1.0);          // black
        case 3: return mix(t < 0.5 ? FROM(uv) : TO(uv), float3(1.3), pow(middle, 4.0));          // flash
        case 4: return mix(TO(uv), FROM(uv), smoothstep(eased * 1.1 - 0.1, eased * 1.1, uv.x));  // wipe
        case 5: {                                                                                // slide
            float x = uv.x + eased;
            return x < 1.0 ? FROM(float2(x, uv.y)) : TO(float2(x - 1.0, uv.y));
        }
        case 6: {                                                                                // circle
            float far = length((uv - 0.5) * HALF_CANVAS * 2.0), edge_at = eased * (length(HALF_CANVAS) + 40.0);
            float3 c = mix(TO(uv), FROM(uv), smoothstep(edge_at - 40.0, edge_at, far));
            return c + 0.9 * middle * float3(0.55, 0.4, 1.0) * exp(-abs(far - edge_at + 20.0) / 14.0);
        }
        case 7: {                                                                                // zoom
            float2 p = uv - 0.5;
            return mix(FROM(p * (1.0 - eased * 0.75) + 0.5), TO(p * (1.0 + (1.0 - eased) * 0.8) + 0.5), smoothstep(0.25, 0.75, t));
        }
        case 8: {                                                                                // blocks
            float own = speckle(floor(uv * HALF_CANVAS * 2.0 / 60.0), 5);
            return mix(FROM(uv), TO(uv), smoothstep(own * 0.8, own * 0.8 + 0.2, t));
        }
        case 9: {                                                                                // glitch
            float row = floor(uv.y * 22.0 + 1.5 * sin(uv.y * 9.0));
            bool gone = speckle(float2(row + 8.0, 3.0), frame / 4) < smoothstep(0.1, 0.9, t);
            float2 at = uv + float2((speckle(float2(row + 8.0, 4.0), frame / 4) - 0.5) * 0.35 * middle, 0.0), apart = float2(0.012 * middle, 0.0);
            return gone ? float3(TO(at + apart).r, TO(at).g, TO(at - apart).b) : float3(FROM(at + apart).r, FROM(at).g, FROM(at - apart).b);
        }
        default: return mix(FROM(uv), TO(uv), t);                                                // fade
    }
    #undef FROM
    #undef TO
}

// a: exposure. While the scene changes, `second` is the one that goes, b its exposure, c how far the new one is,
// from 0 to 1, d the transition, and e 1 when it turned around halfway and runs backwards.
fragment float4 finish_fragment(Screen in [[stage_in]], constant Settings &set [[buffer(0)]], constant uint &frame [[buffer(1)]],
                                texture2d<half> source [[texture(0)]], texture2d<half> second [[texture(1)]]) {
    float3 c;
    if (set.c >= 1.0) c = float3(source.read(uint2(in.position.xy)).rgb) * set.a;
    else if (set.e > 0.5) c = change(int(set.d), 1.0 - set.c, in.uv, frame, source, set.a, second, set.b);
    else c = change(int(set.d), set.c, in.uv, frame, second, set.b, source, set.a);
    // Bends highlights over instead of clipping them, and lets very bright light turn white.
    float peak = max(max(c.r, c.g), max(c.b, 1e-5));
    float bent = peak < 0.7 ? peak : 1.0 - 0.3 * exp(-(peak - 0.7) / 0.3);
    c = to_srgb(mix(c * (bent / peak), float3(bent), saturate((peak - 1.0) / 6.0)));
    // Half a code value of noise hides banding in dark gradients.
    uint2 q = uint2(in.position.xy);
    uint h = (q.x * 0x9E3779B1u) ^ (q.y * 0x85EBCA77u) ^ (frame * 0xC2B2AE3Du);
    h = (h ^ (h >> 15)) * 0x2C1B3C6Du;
    c += (float((h ^ (h >> 13)) & 0xFFFF) / 65535.0 - 0.5) / 255.0;
    return float4(c, 1.0);
}
)msl"
