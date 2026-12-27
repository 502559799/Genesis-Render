#pragma once

struct cgltf_data;
struct cgltf_primitive;

namespace Genesis
{
    struct MeshData;
    namespace ResourceIO
    {
        bool prepareGltfBuffers(cgltf_data &data);
        bool decodeDracoPrimitive(const cgltf_primitive &primitive, MeshData &out);
    }
}
