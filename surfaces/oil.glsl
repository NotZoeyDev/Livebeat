// Colours that change with the angle one looks from, as on a soap bubble. a: how many colours, b: how strong.
void surface(inout Surface s) {
    float edge = 1.0 - dot(s.normal, s.eye);
    vec3 film = 0.5 + 0.5 * cos(6.2832 * (edge * mix(0.6, 3.0, a) + s.place.y * 0.2 + beat / 16.0 + vec3(0.0, 0.33, 0.67)));
    s.color = mix(s.color, film, mix(0.4, 1.0, b));
    s.metal = 0.8;
    s.rough = 0.18;
}
