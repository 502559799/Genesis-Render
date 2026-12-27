#include "resource/gltf_compression.hpp"
#include "resource/resource_types.hpp"
#include "external/cgltf/cgltf.h"
#ifndef GENESIS_SKIP_DRACO
#include "draco/compression/decode.h"
#endif
#include "meshoptimizer/meshoptimizer.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <limits>

namespace Genesis::ResourceIO
{
    namespace
    {
        bool fits(size_t offset, size_t length, size_t capacity)
        {
            return offset <= capacity && length <= capacity - offset;
        }

#ifdef GENESIS_SKIP_MESHOPT
        bool decodeView(cgltf_data &, cgltf_buffer_view &) { return false; }
#else
        bool decodeView(cgltf_data &data, cgltf_buffer_view &view)
        {
            const auto &m = view.meshopt_compression;
            if (!m.buffer || !m.buffer->data || !fits(m.offset, m.size, m.buffer->size) ||
                !m.size || !m.stride || m.stride > 256 || !m.count ||
                m.count > view.size / m.stride || m.stride * m.count != view.size ||
                (view.stride && view.stride != m.stride)) return false;
            const bool vertices = m.mode == cgltf_meshopt_compression_mode_attributes;
            if (vertices ? m.stride % 4 != 0 : ((m.stride != 2 && m.stride != 4) ||
                m.filter != cgltf_meshopt_compression_filter_none)) return false;
            if (m.mode == cgltf_meshopt_compression_mode_triangles && m.count % 3) return false;

            // cgltf_free owns view.data, including on a subsequent validation error.
            void *dst = data.memory.alloc_func(data.memory.user_data, view.size);
            if (!dst) return false;
            view.data = dst;
            const auto *src = static_cast<const unsigned char *>(m.buffer->data) + m.offset;
            int status = -1;
            switch (m.mode)
            {
            case cgltf_meshopt_compression_mode_attributes:
                status = meshopt_decodeVertexBuffer(dst, m.count, m.stride, src, m.size);
                break;
            case cgltf_meshopt_compression_mode_triangles:
                status = meshopt_decodeIndexBuffer(dst, m.count, m.stride, src, m.size);
                break;
            case cgltf_meshopt_compression_mode_indices:
                status = meshopt_decodeIndexSequence(dst, m.count, m.stride, src, m.size);
                break;
            default: return false;
            }
            if (status != 0) return false;
            switch (m.filter)
            {
            case cgltf_meshopt_compression_filter_none: break;
            case cgltf_meshopt_compression_filter_octahedral:
                if (m.stride != 4 && m.stride != 8) return false;
                meshopt_decodeFilterOct(dst, m.count, m.stride);
                break;
            case cgltf_meshopt_compression_filter_quaternion:
                if (m.stride != 8) return false;
                meshopt_decodeFilterQuat(dst, m.count, m.stride);
                break;
            case cgltf_meshopt_compression_filter_exponential:
                meshopt_decodeFilterExp(dst, m.count, m.stride);
                break;
            case cgltf_meshopt_compression_filter_color:
                if (m.stride != 4 && m.stride != 8) return false;
                meshopt_decodeFilterColor(dst, m.count, m.stride);
                break;
            default: return false;
            }
            return true;
        }
#endif
    }

    bool prepareGltfBuffers(cgltf_data &data)
    {
        // The virtual fallback buffer of a compressed GLB can have no backing
        // bytes. Validate its declared ranges, then install decoded views before
        // cgltf inspects indices, animation samplers or sparse accessors.
        size_t remaining = 512u * 1024u * 1024u;
        for (size_t i = 0; i < data.buffer_views_count; ++i)
        {
            auto &view = data.buffer_views[i];
            if (!view.buffer || !fits(view.offset, view.size, view.buffer->size)) return false;
            if (view.has_meshopt_compression)
            {
                if (view.size > remaining || !decodeView(data, view)) return false;
                remaining -= view.size;
            }
            else if (!view.buffer->data) return false;
        }
        for (size_t i = 0; i < data.accessors_count; ++i)
        {
            const auto &a = data.accessors[i];
            const size_t width = cgltf_calc_size(a.type, a.component_type);
            if (!width || !a.count || a.stride < width) return false;
            if (a.buffer_view && (!fits(a.offset, width, a.buffer_view->size) ||
                a.count - 1 > (a.buffer_view->size - a.offset - width) / a.stride)) return false;
            if (!a.is_sparse) continue;
            const auto &s = a.sparse;
            size_t step = cgltf_component_size(s.indices_component_type);
            if (!step || s.count > a.count || s.count > s.values_buffer_view->size / width ||
                s.count > s.indices_buffer_view->size / step ||
                !fits(s.values_byte_offset, s.count * width, s.values_buffer_view->size) ||
                !fits(s.indices_byte_offset, s.count * step, s.indices_buffer_view->size)) return false;
        }
        return true;
    }

#ifdef GENESIS_SKIP_DRACO
    bool decodeDracoPrimitive(const cgltf_primitive &, MeshData &) { return false; }
#else
    bool decodeDracoPrimitive(const cgltf_primitive &prim, MeshData &out)
    {
        const auto &compressed = prim.draco_mesh_compression;
        const auto *view = compressed.buffer_view;
        if (!view || !view->size || !compressed.attributes_count) return false;
        draco::DecoderBuffer input;
        input.Init(reinterpret_cast<const char *>(cgltf_buffer_view_data(view)), view->size);
        draco::Decoder decoder;
        auto result = decoder.DecodeMeshFromBuffer(&input);
        if (!result.ok()) return false;
        auto &mesh = *result.value();
        if (mesh.num_points() != out.vertices.size() || !mesh.num_faces() ||
            (prim.indices && prim.type == cgltf_primitive_type_triangles &&
             prim.indices->count != size_t(mesh.num_faces()) * 3)) return false;

        // Unique ids in the extension are local to Draco, not accessor ids.
        // Leave non-compressed attributes on the regular cgltf path.
        for (size_t i = 0; i < compressed.attributes_count; ++i)
        {
            const auto &attr = compressed.attributes[i];
            const auto *accessor = cgltf_find_accessor(&prim, attr.type, attr.index);
            const auto *values = mesh.GetAttributeByUniqueId(attr.draco_id);
            if (!accessor || !values || values->num_components() != cgltf_num_components(accessor->type))
                return false;
            float scale = 1.f;
            if (accessor->normalized && !values->normalized())
            {
                switch (values->data_type())
                {
                case draco::DT_UINT8: scale = 1.f / 255.f; break;
                case draco::DT_INT8: scale = 1.f / 127.f; break;
                case draco::DT_UINT16: scale = 1.f / 65535.f; break;
                case draco::DT_INT16: scale = 1.f / 32767.f; break;
                default: break;
                }
            }
            // Resolve the semantic once per attribute, outside the vertex loop.
            auto copy = [&](auto member) {
                const int width = int(std::size(out.vertices.front().*member));
                if (width != values->num_components()) return false;
                for (uint32_t v = 0; v < mesh.num_points(); ++v)
                {
                    auto id = values->mapped_index(draco::PointIndex(v));
                    auto *dst = out.vertices[v].*member;
                    if (id.value() >= values->size() || !values->ConvertValue<float>(id, width, dst)) return false;
                    if (scale != 1.f)
                        for (int k = 0; k < width; ++k) dst[k] = std::max(-1.f, dst[k] * scale);
                }
                return true;
            };
            if (!attr.name || out.vertices.empty()) return false;
            if (!std::strcmp(attr.name, "POSITION") && !copy(&Vertex::position)) return false;
            if (!std::strcmp(attr.name, "NORMAL") && !copy(&Vertex::normal)) return false;
            if (!std::strcmp(attr.name, "TEXCOORD_0") && !copy(&Vertex::uv0)) return false;
            if (!std::strcmp(attr.name, "TEXCOORD_1") && !copy(&Vertex::uv1)) return false;
            if (!std::strcmp(attr.name, "TANGENT") && !copy(&Vertex::tangent)) return false;
            if (!std::strcmp(attr.name, "JOINTS_0") && !copy(&Vertex::joints)) return false;
            if (!std::strcmp(attr.name, "WEIGHTS_0") && !copy(&Vertex::weights)) return false;
        }
        out.indices.resize(size_t(mesh.num_faces()) * 3);
        for (uint32_t f = 0; f < mesh.num_faces(); ++f)
        {
            const auto &face = mesh.face(draco::FaceIndex(f));
            for (int j = 0; j < 3; ++j) out.indices[size_t(f) * 3 + j] = face[j].value();
        }
        return true;
    }
#endif
}
