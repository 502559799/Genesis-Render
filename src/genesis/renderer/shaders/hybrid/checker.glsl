// Integrate each square wave over its projected footprint to suppress horizon aliasing.
float checkerFactor(vec2 position, vec2 footprint)
{
    vec2 w = max(footprint, vec2(0.001));
    vec2 a = abs(fract((position - w * 0.5) * 0.5) * 2.0 - 1.0);
    vec2 b = abs(fract((position + w * 0.5) * 0.5) * 2.0 - 1.0);
    vec2 average = clamp((b - a) / w, -1.0, 1.0);
    return 0.84 - 0.16 * average.x * average.y;
}
