// A terminal graph pass can perform the Viewport Output transfer itself.
// FgParams.p5.x selects intermediate (0), gamma (1), or sRGB (2).
vec4 gsPostOutput(vec4 value)
{
    if (u_fg5.x < 0.5) return value;
    vec3 c = gsSaturate(value.rgb);
    c = u_fg5.x > 1.5 ? gsLinearToSrgb(c) : pow(c, vec3(1.0 / max(0.1, u_fg2.w)));
    return vec4(gsSaturate(c), 1.0);
}
