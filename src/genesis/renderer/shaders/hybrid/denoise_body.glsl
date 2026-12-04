uint packRGBA(vec3 color)
{
    color = pow(max(color, vec3(0.0)), vec3(1.0 / 2.2));
    uvec3 c = uvec3(clamp(color, vec3(0.0), vec3(1.0)) * 255.0 + 0.5);
    return c.x | (c.y << 8u) | (c.z << 16u) | (255u << 24u);
}

void main()
{
    uint x = PIXEL_X;
    uint y = PIXEL_Y;
    uint width = params.sizes.x;
    uint height = params.sizes.y;
    if (x >= width || y >= height) return;
    uint index = y * width + x;
    vec3 center_position = texelFetch(u_denoise_position, ivec2(x, y), 0).xyz;
    vec3 center_normal = texelFetch(u_denoise_normal, ivec2(x, y), 0).xyz;
    vec4 center = INPUT(ivec2(x, y), index);
    int radius = int(params.settings.x + 0.5);
    if (radius <= 0 || dot(center_normal, center_normal) < 0.5)
    {
        WRITE_PACKED(index, packRGBA(center.rgb));
        return;
    }
    vec4 sum = vec4(0.0);
    float weight_sum = 0.0;
    for (int dy = -2; dy <= 2; ++dy)
    {
        for (int dx = -2; dx <= 2; ++dx)
        {
            if (abs(dx) > radius || abs(dy) > radius) continue;
            ivec2 p = ivec2(int(x) + dx, int(y) + dy);
            if (p.x < 0 || p.y < 0 || p.x >= int(width) || p.y >= int(height)) continue;
            uint sample_index = uint(p.y) * width + uint(p.x);
            vec3 sample_position = texelFetch(u_denoise_position, p, 0).xyz;
            vec3 sample_normal = texelFetch(u_denoise_normal, p, 0).xyz;
            float spatial = exp(-float(dx * dx + dy * dy) * 0.35);
            float position_weight = exp(-length(sample_position - center_position) * params.settings.y);
            float normal_weight = pow(max(dot(sample_normal, center_normal), 0.0), params.settings.z);
            // Reject samples across a hard shadow boundary on the same surface.
            vec4 sample_color = INPUT(p, sample_index);
            float radiance_weight = exp(-length(sample_color.rgb - center.rgb) * 14.0);
            float weight = spatial * position_weight * normal_weight * radiance_weight;
            sum += sample_color * weight;
            weight_sum += weight;
        }
    }
    WRITE_PACKED(index, packRGBA(weight_sum > 0.0 ? sum.rgb / weight_sum : center.rgb));
}
