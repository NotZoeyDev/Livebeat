// Folds of coloured silk that swell with the music. Written the way Shadertoy wants it:
// iTime runs, and iChannel0 holds the spectrum in its first row, low notes on the left.
// Change something, save, and pick this file again in the Shader node to see it.
void mainImage(out vec4 color, in vec2 place) {
    vec2 p = (2.0 * place - iResolution.xy) / iResolution.y;
    float bass = texture(iChannel0, vec2(0.05, 0.25)).x;
    float treble = texture(iChannel0, vec2(0.6, 0.25)).x;
    for (float i = 1.0; i < 5.0; i++) {
        p.x += (0.45 + bass * 0.2) / i * sin(i * 1.7 * p.y + iTime * 0.5 + i);
        p.y += 0.45 / i * cos(i * 1.5 * p.x + iTime * 0.4);
    }
    float fold = 0.5 + 0.5 * sin(3.0 * p.x + 2.0 * p.y);
    vec3 hue = 0.5 + 0.5 * cos(vec3(0.0, 2.1, 4.2) + 2.5 * p.y + iTime * 0.2);
    vec3 silk = mix(vec3(0.05, 0.02, 0.12), hue, pow(fold, 1.5));
    silk += pow(fold, 18.0) * (0.25 + treble);
    color = vec4(silk, 1.0);
}
