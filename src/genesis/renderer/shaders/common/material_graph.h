// Bounded straight-line RGB program shared by all authored graphs. One uniform
// control path per draw. The CPU compiler emits only live nodes in dependency
// order, so register 0 is a safe default for every disconnected input.
void gsApplyGraph(vec3 N, vec3 V, inout vec3 base, inout vec3 emission,
                  inout float roughness, inout float metallic)
{
    vec3 r[GS_GRAPH_LIMIT + 1];
    r[0] = vec3(0.0);
    // Successive operations often consume the last result. Forward it
    // directly to avoid a dependent, dynamically indexed array read.
    vec3 previous = vec3(0.0);
    for (int i = 0; i < GS_GRAPH_LIMIT; ++i)
    {
        vec4 word = u_graph_code[i];
        int op = int(word.x);
        if (op == 0) break;
        vec3 value = word.yzw;
        // All lanes in this draw select the same operation. Only math
        // instructions need register reads. Literals keep the RGB payload.
        if (op >= GS_OP_ADD)
        {
            vec3 a = int(word.y) == i ? previous : r[int(word.y)];
            vec3 b = int(word.z) == i ? previous : r[int(word.z)];
            switch (op)
            {
                case GS_OP_ADD: value = a + b; break;
                case GS_OP_SUB: value = a - b; break;
                case GS_OP_MUL: value = a * b; break;
                case GS_OP_DIV: value = a * sign(b) / max(abs(b), vec3(1e-5)); break;
                case GS_OP_MIX: value = mix(a, b, r[int(word.w)]); break;
                case GS_OP_SIN: value = sin(a); break;
                case GS_OP_ABS: value = abs(a); break;
                case GS_OP_FRACT: value = fract(a); break;
                case GS_OP_SATURATE: value = clamp(a, 0.0, 1.0); break;
                case GS_OP_DOT: value = vec3(dot(a, b)); break;
                case GS_OP_STEP: value = step(a, b); break;
                case GS_OP_RED: value = a.rrr; break;
                case GS_OP_GREEN: value = a.ggg; break;
                case GS_OP_BLUE: value = a.bbb; break;
            }
        }
        else
        {
            switch (op)
            {
                case GS_OP_BASE: value = base; break;
                case GS_OP_EMISSION: value = emission; break;
                case GS_OP_U: value = vec3(v_uv0.x); break;
                case GS_OP_V: value = vec3(v_uv0.y); break;
                case GS_OP_TIME: value = vec3(u_frame_params.x); break;
                case GS_OP_RIM: value = vec3(1.0 - clamp(dot(N, V), 0.0, 1.0)); break;
                case GS_OP_NORMAL: value = N; break;
                case GS_OP_POSITION: value = v_world_position; break;
                case GS_OP_ROUGHNESS: value = vec3(roughness); break;
                case GS_OP_METALLIC: value = vec3(metallic); break;
            }
        }
        previous = clamp(value, -65504.0, 65504.0);
        r[i + 1] = previous;
    }
    ivec4 dst = ivec4(u_graph_outputs);
    // Only the editor's transient node preview sets a negative base output.
    // Preserve the original inputs until all operations have been evaluated.
    if (dst.x < 0) base = vec3(0.0);
    else if (dst.x > 0) base = clamp(r[dst.x], 0.0, 1.0);
    if (dst.y > 0) emission = max(r[dst.y], vec3(0.0));
    if (dst.z > 0) roughness = clamp(r[dst.z].x, 0.0, 1.0);
    if (dst.w > 0) metallic = clamp(r[dst.w].x, 0.0, 1.0);
}
