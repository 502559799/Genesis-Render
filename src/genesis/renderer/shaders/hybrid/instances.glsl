// std140, mirrored by InstanceData in hybrid_pipeline.cpp.
struct HybridInstanceData {
    mat4 world;
    mat4 inverse_world;
    vec4 tint;
    vec4 material;
};
GS_UBO(0, 13, HybridInstances) { HybridInstanceData entries[64]; } scene_instances;
