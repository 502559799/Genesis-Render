#version 410 core
layout(location=0) out vec4 frag_color;
#define PIXEL_X uint(gl_FragCoord.x)
#define PIXEL_Y uint(gl_FragCoord.y)
layout(std140) uniform HybridTraceParams { uvec4 sizes; vec4 camera_pos; vec4 sky_view; vec4 sun_direction; vec4 settings; } params;
uniform samplerBuffer vertex_data, primitive_colors;
uniform usamplerBuffer index_words, bvh_nodes, primitive_ids, tlas_nodes, instance_order;
uniform sampler2D u_gbuffer_position, u_gbuffer_normal, u_gbuffer_albedo, u_gbuffer_material;
struct BVHNode { vec3 bounds_min; uint left_first; vec3 bounds_max; uint count; };
BVHNode loadNode(usamplerBuffer source, uint i) {
    uvec4 a = texelFetch(source, int(2u*i));
    uvec4 b = texelFetch(source, int(2u*i+1u));
    return BVHNode(uintBitsToFloat(a.xyz), a.w, uintBitsToFloat(b.xyz), b.w);
}
#define VERTEX(i) texelFetch(vertex_data, int(i)).x
#define INDEX_WORD(i) texelFetch(index_words, int(i)).x
#define NODE(i) loadNode(bvh_nodes, i)
#define TOP_NODE(i) loadNode(tlas_nodes, i)
#define INSTANCE_INDEX(i) texelFetch(instance_order, int(i)).x
#define GS_UBO(s,b,name) layout(std140) uniform name
#define PRIMITIVE(i) texelFetch(primitive_ids, int(i)).x
#define MATERIAL(i) texelFetch(primitive_colors, int(i))
#define WRITE_COLOR(i, c) frag_color = (c)
