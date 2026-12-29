// Rings of light that run up the body, one with every beat. a: how close they are, b: how thin.
void surface(inout Surface s) {
    float at = fract(s.place.y * mix(0.5, 3.0, a) - beat * 0.5);
    float ring = pow(at, mix(3.0, 24.0, b));
    s.glow += ring * (2.0 + 4.0 * kick);
    s.color = mix(s.color * 0.15, s.color, ring);
}
