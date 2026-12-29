R"msl(
// --- 3D ---

// The twin of `VizCorner` in native/viz.h. Bit k of `edges` says whether the side across from corner k shows.
struct Corner {
    packed_float3 at, normal;
    packed_float2 uv;
    uint edges;
};
// The camera, then the air and the lamp as the camera sees it, then where a body is.
struct ViewSettings {
    float to_x, to_y, to_z, orbit, tilt, roll, distance, lens;
    float fog, fog_from, lamp_x, lamp_y, lamp_z, spare_a, spare_b, spare_c;
    float x, y, z, spin, tumble, lean, size, spread;
};
struct SolidSettings { float hue, rainbow, colour, light, lines, look, copies, stagger, taken, pixel, arrange; }; // `pixel` in points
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

vertex SolidVertex solid_vertex(uint v [[vertex_id]], uint i [[instance_id]], const device Corner *corners [[buffer(0)]],
                                constant ViewSettings &view [[buffer(1)]], constant SolidSettings &set [[buffer(2)]]) {
    const device Corner &c = corners[v];
    // Each a little ahead of the one before unless they go alike, and the last one grows as it comes.
    float own = float(i) * 0.137 * set.stagger, grown = saturate(set.copies - float(i));
    float spin = (view.spin + own) * 2.0 * PI, tumble = (view.tumble + own * 0.7) * 2.0 * PI;
    float lean = view.lean * 2.0 * PI;
    float3 at = around_z(around_x(around_y(float3(c.at) * view.size * grown, spin), tumble), lean) + arranged(int(set.arrange), i, set.copies) * view.spread;
    float3 normal = around_z(around_x(around_y(float3(c.normal), spin), tumble), lean);
    at = facing(at + float3(view.x - view.to_x, view.y - view.to_y, view.z - view.to_z), view);
    at.z -= view.distance;
    SolidVertex out;
    out.position = float4(at.x * view.lens * 9.0 / 16.0, at.y * view.lens, (-at.z - NEAR) * FAR / (FAR - NEAR), -at.z);
    out.normal = facing(normal, view);
    out.eye = -at;
    out.uv = c.uv;
    out.across = float3(v % 3 == 0, v % 3 == 1, v % 3 == 2);
    out.shows = float3(c.edges & 1, c.edges >> 1 & 1, c.edges >> 2 & 1);
    out.hue = set.hue + set.rainbow * float(i) / max(ceil(set.copies), 1.0);
    out.depth = -at.z;
    return out;
}

static float3 paint(float light, float hue, float colour) {
    return max(from_oklab(float3(light, cos(hue * 2.0 * PI) * colour * 0.32, sin(hue * 2.0 * PI) * colour * 0.32)), 0.0);
}

fragment half4 solid_fragment(SolidVertex in [[stage_in]], bool front [[front_facing]], constant ViewSettings &view [[buffer(1)]], constant SolidSettings &set [[buffer(2)]],
                              texture2d<half> drawing [[texture(0)]]) {
    constexpr sampler tiled(filter::linear, address::repeat);
    float3 base = paint(set.light, in.hue, set.colour);
    float3 normal = normalize(in.normal), eye = normalize(in.eye);
    float2 uv = in.uv;
    // The back of a card shows its picture the right way round too.
    if (dot(normal, eye) < 0.0) { normal = -normal; uv.x = 1.0 - uv.x; }
    float cover = 1.0;
    float3 own = 0.0; // light of its own
    if (set.taken > 0.5) {
        half4 c = drawing.sample(tiled, uv);
        // Light that covers nothing shines on the body; the rest is painted on it.
        base = base * (1.0 - float(c.a)) * 0.35 + float3(c.rgb);
        own = float3(c.rgb) * 0.35;
    }
    float3 lamp = normalize(float3(view.lamp_x, view.lamp_y, view.lamp_z));
    float lit = saturate(dot(normal, lamp)) * 0.85 + 0.15 + 0.12 * normal.y;
    float shine = pow(saturate(dot(normal, normalize(lamp + eye))), 48.0) * (set.taken > 0.5 ? 0.2 : 0.6), rim = pow(1.0 - saturate(dot(normal, eye)), 3.0);
    float3 color = base * max(lit, 0.05) + own + shine + paint(0.7, in.hue + 0.12, set.colour) * rim * 0.45;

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
        case BOTH_LOOK: color = color * (set.taken > 0.5 ? 0.9 : 0.22) + glow; break;
        default: break;
    }
    return half4(half3(color * haze), half(cover));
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
