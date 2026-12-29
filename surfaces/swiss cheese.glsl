// Holes that grow with every kick. a: how many, b: how large.
void surface(inout Surface s) {
    vec3 p = s.place * mix(1.5, 6.0, a), cell = fract(p) - 0.5;
    if (length(cell) < mix(0.35, 0.68, b) + kick * 0.05) s.alpha = 0.0;
}
