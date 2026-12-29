// Dark rock with glowing cracks that breathe with the bass. a: size of the rocks, b: how wide the cracks are.
float hash(vec3 p) { p = fract(p * 0.3183099 + 0.1); p *= 17.0; return fract(p.x * p.y * p.z * (p.x + p.y + p.z)); }
float noise(vec3 p) {
    vec3 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(mix(hash(i), hash(i + vec3(1, 0, 0)), f.x), mix(hash(i + vec3(0, 1, 0)), hash(i + vec3(1, 1, 0)), f.x), f.y),
               mix(mix(hash(i + vec3(0, 0, 1)), hash(i + vec3(1, 0, 1)), f.x), mix(hash(i + vec3(0, 1, 1)), hash(i + vec3(1, 1, 1)), f.x), f.y), f.z);
}

void surface(inout Surface s) {
    vec3 p = s.place * mix(2.0, 9.0, a) + vec3(0.0, time * 0.08, s.copy * 7.0);
    float n = noise(p) * 0.6 + noise(p * 2.1) * 0.3 + noise(p * 4.3) * 0.1;
    float crack = 1.0 - smoothstep(0.0, mix(0.02, 0.16, b), abs(n - 0.5));
    vec3 rock = s.color * (0.08 + 0.25 * noise(p * 6.0));
    vec3 hot = mix(vec3(1.0, 0.25, 0.02), vec3(1.0, 0.8, 0.3), crack);
    s.color = mix(rock, hot, crack);
    s.rough = 0.9;
    s.metal = 0.0;
    s.glow = crack * (1.5 + 3.0 * lows);
}
