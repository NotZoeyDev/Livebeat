// Thin lines all over, brighter with the highs. a: how close they are, b: how thick.
void surface(inout Surface s) {
    vec3 p = s.place * mix(1.0, 8.0, a), wide = max(fwidth(p), 1e-4);
    vec3 far = abs(fract(p + 0.5) - 0.5) / wide;
    // Only across the way a line runs, or flat faces would be one line all over.
    far += step(wide, vec3(1e-3)) * 100.0;
    float line = 1.0 - smoothstep(0.0, mix(1.0, 5.0, b), min(far.x, min(far.y, far.z)));
    s.glow += line * (1.0 + 3.0 * highs);
    s.color *= mix(0.12, 1.0, line);
}
