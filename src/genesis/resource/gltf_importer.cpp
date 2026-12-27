/*
 * Genesis Render - glTF 2.0 / GLB importer (cgltf based)
 *
 * glTF is already +Y up / right handed / -Z forward, which matches the engine
 * convention, so no coordinate conversion is required here (unlike FBX).
 *
 * Supported:
 *   - meshes with POSITION / NORMAL / TANGENT / TEXCOORD_0 / TEXCOORD_1 /
 *     JOINTS_0 / WEIGHTS_0 attributes
 *   - u8/u16/u32 index buffers
 *   - pbrMetallicRoughness materials incl. all five texture slots
 *   - embedded images (GLB buffer views) and external image URIs
 *   - full node hierarchy and scenes
 *   - KHR material extensions including packed surface/volume, sheen,
 *     anisotropy, independent coat normals, emissive strength and unlit
 *   - morph targets, sparse accessors, Draco and EXT/KHR Meshopt compression.
 */
#include "resource/ktx2.hpp"
#include "resource/resource_types.hpp"
#include "resource/gltf_compression.hpp"
#include "animation/animation.hpp"
#include "foundation_layer/genesis_log.hpp"
#include "external/json.hpp"

#include "external/cgltf/cgltf.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace Genesis
{
    namespace ResourceIO
    {
        namespace
        {
            const cgltf_accessor *findAttribute(const cgltf_primitive &prim, const char *name)
            {
                for (cgltf_size i = 0; i < prim.attributes_count; ++i)
                {
                    if (prim.attributes[i].name && std::strcmp(prim.attributes[i].name, name) == 0)
                        return prim.attributes[i].data;
                }
                return nullptr;
            }

            // Embedded Basis data must survive cgltf_free without being
            // expanded to RGBA before the destination GPU is selected.
            bool resolveTexture(const cgltf_image *image, const cgltf_data *data,
                                ModelData &model, TextureRef &out, bool srgb,
                                const std::string &base_dir)
            {
                auto embedded = [&](const uint8_t *ptr, size_t size) {
                    if (Ktx2::isContainer(ptr, size))
                    {
                        auto payload = std::make_shared<Ktx2::Bytes>(ptr, ptr + size);
                        Ktx2::Info info;
                        std::string error;
                        if (!Ktx2::inspect(*payload, info, error))
                        {
                            GEN_LOG_WARN("[glTF] %s", error.c_str());
                            return false;
                        }
                        out.ktx2 = std::move(payload);
                    }
                    else
                    {
                        out.embedded = loadImageFromMemory(ptr, size, image->name ? image->name : "embedded");
                        if (!out.embedded)
                        {
                            GEN_LOG_WARN("[glTF] failed to decode embedded image '%s'", image->name ? image->name : "?");
                            return false;
                        }
                        model.images.push_back(out.embedded);
                    }
                    out.srgb = srgb;
                    out.valid = true;
                    return true;
                };
                if (image->buffer_view && cgltf_buffer_view_data(image->buffer_view))
                    return embedded(cgltf_buffer_view_data(image->buffer_view), image->buffer_view->size);

                if (image->uri && image->uri[0])
                {
                    std::string uri = image->uri;
                    if (uri.compare(0, 5, "data:") == 0)
                    {
                        const size_t comma = uri.find(";base64,");
                        if (comma == std::string::npos) return false;
                        const char *encoded = uri.c_str() + comma + 8;
                        const size_t len = uri.size() - comma - 8;
                        if (len < 4 || len % 4) return false;
                        const size_t bytes = len / 4 * 3 - (encoded[len - 1] == '=') - (encoded[len - 2] == '=');
                        cgltf_options options{};
                        options.memory = data->memory;
                        void *raw = nullptr;
                        if (cgltf_load_buffer_base64(&options, bytes, encoded, &raw) != cgltf_result_success) return false;
                        const bool ok = embedded(static_cast<const uint8_t *>(raw), bytes);
                        options.memory.free_func(options.memory.user_data, raw);
                        return ok;
                    }
                    cgltf_decode_uri(uri.data());
                    uri.resize(std::strlen(uri.c_str()));
                    std::string full = base_dir.empty() ? uri : joinPath(base_dir, uri);
                    out.path = full;
                    out.srgb = srgb;
                    out.valid = true;
                    return true;
                }
                return false;
            }

            // Keep full-resolution independent texture coordinates per channel.
            // Only channels that share a GPU image are resampled to its largest extent.
            TextureRef packChannels(const TextureRef (&refs)[4], const int (&channels)[4],
                                    ModelData &model, const char *name, bool srgb)
            {
                // Some exporters already store sheen RGB and roughness A together.
                // Preserve the shared image (or its lazy file reference) in that case.
                if (refs[0].valid)
                {
                    bool as_is = true;
                    for (int c = 0; c < 4; ++c)
                        as_is &= channels[c] == c && refs[c].valid && refs[c].embedded == refs[0].embedded &&
                                 refs[c].ktx2 == refs[0].ktx2 && refs[c].path == refs[0].path;
                    if (as_is) return refs[0];
                }
                std::shared_ptr<ImageData> inputs[4];
                uint32_t w = 0, h = 0;
                for (int c = 0; c < 4; ++c)
                {
                    if (!refs[c].valid) continue;
                    auto &image = inputs[c];
                    image = refs[c].embedded;
                    if (refs[c].ktx2)
                    {
                        for (int k = 0; k < c; ++k)
                            if (refs[k].ktx2 == refs[c].ktx2) image = inputs[k];
                        if (!image) image = Ktx2::preview(*refs[c].ktx2, name);
                    }
                    if (!image && !refs[c].path.empty())
                    {
                        for (int k = 0; k < c; ++k)
                            if (refs[k].path == refs[c].path) image = inputs[k];
                        if (!image) image = loadImage(refs[c].path);
                    }
                    if (!image || image->channels != 4 || image->is_hdr || !image->width || !image->height ||
                        image->pixels.size() != image->ldrSizeBytes()) { image.reset(); continue; }
                    w = std::max(w, image->width);
                    h = std::max(h, image->height);
                }
                if (!w || !h) return {};
                if (uint64_t(w) * h > 4096u * 4096u)
                {
                    const double scale = 4096.0 / std::max(w, h);
                    w = std::max(1u, uint32_t(w * scale));
                    h = std::max(1u, uint32_t(h * scale));
                }
                auto packed = std::make_shared<ImageData>();
                packed->name = name;
                packed->width = w;
                packed->height = h;
                packed->pixels.resize(size_t(w) * h * 4, 255);
                for (int c = 0; c < 4; ++c)
                {
                    if (!inputs[c]) continue;
                    const auto &src = *inputs[c];
                    for (uint32_t y = 0; y < h; ++y)
                    {
                        const size_t row = size_t(y) * src.height / h * src.width;
                        for (uint32_t x = 0; x < w; ++x)
                        {
                            const size_t index = row + size_t(x) * src.width / w;
                            packed->pixels[(size_t(y) * w + x) * 4 + c] = src.pixels[index * 4 + channels[c]];
                        }
                    }
                }
                model.images.push_back(packed);
                return {"", packed, srgb, true};
            }

            Math::Mat4 cgltfNodeMatrix(const cgltf_node *node)
            {
                if (node->has_matrix)
                {
                    // cgltf stores column major, same as our Mat4
                    return Math::Mat4(node->matrix);
                }
                Math::Vec3 t(node->translation[0], node->translation[1], node->translation[2]);
                Math::Quat r(node->rotation[0], node->rotation[1], node->rotation[2], node->rotation[3]);
                Math::Vec3 s(node->scale[0], node->scale[1], node->scale[2]);
                return Math::Mat4::compose(t, r, s);
            }
        } // namespace

        std::shared_ptr<ModelData> loadGltfModel(const std::string &path)
        {
            cgltf_options options{};
            options.type = cgltf_file_type_invalid; // let cgltf detect glTF vs GLB
            cgltf_data *data = nullptr;
            cgltf_result result = cgltf_parse_file(&options, path.c_str(), &data);
            if (result != cgltf_result_success || !data)
            {
                GEN_LOG_ERROR("[glTF] cgltf_parse_file failed for %s (result=%d)", path.c_str(), (int)result);
                return nullptr;
            }
            std::unique_ptr<cgltf_data, decltype(&cgltf_free)> owner(data, cgltf_free);
            result = cgltf_load_buffers(&options, data, path.c_str());
            if (result != cgltf_result_success)
            {
                GEN_LOG_ERROR("[glTF] cgltf_load_buffers failed for %s (result=%d)", path.c_str(), (int)result);
                return nullptr;
            }
            if (!prepareGltfBuffers(*data))
            {
                GEN_LOG_ERROR("[glTF] invalid buffer range or Meshopt stream in %s", path.c_str());
                return nullptr;
            }
            result = cgltf_validate(data);
            if (result != cgltf_result_success)
            {
                GEN_LOG_ERROR("[glTF] %s failed validation (result=%d)", path.c_str(), (int)result);
                return nullptr;
            }

            auto model = std::make_shared<ModelData>();
            model->name = data->scenes_count && data->scenes[0].name ? data->scenes[0].name : pathFilename(path);
            if (model->name.empty()) model->name = pathFilename(path);
            model->source_path = path;
            model->importer = (data->file_type == cgltf_file_type_glb) ? "glb" : "gltf";

            std::string base_dir = pathDirectory(path);

            //--------------------------------------------------------------
            // Materials
            //--------------------------------------------------------------
            std::vector<TextureRef> resolved(data->images_count);
            auto texture = [&](const cgltf_texture_view &slot, bool srgb) {
                if (!slot.texture) return TextureRef{};
                for (auto *image : {slot.texture->basisu_image, slot.texture->image})
                {
                    if (!image) continue;
                    auto &ref = resolved[image - data->images];
                    if (!ref.valid && !resolveTexture(image, data, *model, ref, srgb, base_dir)) continue;
                    TextureRef result = ref;
                    result.srgb = srgb;
                    return result;
                }
                return TextureRef{};
            };
            for (cgltf_size i = 0; i < data->materials_count; ++i)
            {
                const cgltf_material &src = data->materials[i];
                MaterialData m;
                m.name = src.name && src.name[0] ? src.name : ("material_" + std::to_string(i));

                const cgltf_pbr_metallic_roughness &pbr = src.pbr_metallic_roughness;
                m.base_color_factor = Math::Color(pbr.base_color_factor[0], pbr.base_color_factor[1],
                                                  pbr.base_color_factor[2], pbr.base_color_factor[3]);
                m.metallic_factor = pbr.metallic_factor;
                m.roughness_factor = pbr.roughness_factor;
                if (src.has_clearcoat)
                {
                    m.clearcoat = src.clearcoat.clearcoat_factor;
                    m.clearcoat_roughness = src.clearcoat.clearcoat_roughness_factor;
                }
                if (src.has_transmission) m.transmission = src.transmission.transmission_factor;
                if (src.has_ior) m.ior = src.ior.ior;
                if (src.has_volume) m.transmission_thickness = src.volume.thickness_factor;
                if (src.has_anisotropy)
                {
                    m.anisotropy = src.anisotropy.anisotropy_strength;
                    m.anisotropy_rotation = src.anisotropy.anisotropy_rotation;
                }
                m.unlit = src.unlit;
                if (src.has_emissive_strength) m.emissive_strength = src.emissive_strength.emissive_strength;
                if (src.has_sheen)
                {
                    const auto &c = src.sheen.sheen_color_factor;
                    m.sheen_color = Math::Color(c[0], c[1], c[2], 1);
                    m.sheen_roughness = src.sheen.sheen_roughness_factor;
                }
                if (src.has_volume && src.volume.attenuation_distance < std::numeric_limits<float>::max())
                {
                    const auto &c = src.volume.attenuation_color;
                    m.attenuation_color = Math::Color(c[0], c[1], c[2], 1);
                    m.attenuation_distance = src.volume.attenuation_distance;
                }
                const auto &coat = src.clearcoat;
                auto extension = [&](const cgltf_texture_view &slot, unsigned bit, bool srgb = false) {
                    if (slot.texture && slot.texcoord == 1) m.extension_uv1 |= 1u << bit;
                    return texture(slot, srgb);
                };
                const TextureRef optical[] = {extension(coat.clearcoat_texture, 0), extension(coat.clearcoat_roughness_texture, 1),
                    extension(src.transmission.transmission_texture, 2), extension(src.volume.thickness_texture, 3)};
                m.surface_map = packChannels(optical, {0,1,0,1}, *model, "glTF.surface", false);
                auto tint = extension(src.sheen.sheen_color_texture, 4, true);
                const TextureRef fabric[] = {tint, tint, tint, extension(src.sheen.sheen_roughness_texture, 5)};
                m.sheen_map = packChannels(fabric, {0,1,2,3}, *model, "glTF.sheen", true);
                m.coat_normal = extension(coat.clearcoat_normal_texture, 6);
                if (m.coat_normal.valid) m.coat_normal_scale = coat.clearcoat_normal_texture.scale;
                m.anisotropy_map = extension(src.anisotropy.anisotropy_texture, 7);
                m.emissive_factor = Math::Color(src.emissive_factor[0], src.emissive_factor[1], src.emissive_factor[2], 1.0f);
                m.normal_scale = src.normal_texture.texture ? src.normal_texture.scale : 1.0f;
                m.occlusion_strength = src.occlusion_texture.texture ? src.occlusion_texture.scale : 1.0f; // cgltf stores occlusion strength in `scale`
                m.alpha_cutoff = src.alpha_cutoff;
                m.double_sided = src.double_sided;
                switch (src.alpha_mode)
                {
                case cgltf_alpha_mode_mask: m.alpha_mode = MaterialData::AlphaMode::Mask; break;
                case cgltf_alpha_mode_blend: m.alpha_mode = MaterialData::AlphaMode::Blend; break;
                default: m.alpha_mode = MaterialData::AlphaMode::Opaque; break;
                }

                m.base_color = texture(pbr.base_color_texture, true);
                m.metallic_roughness = texture(pbr.metallic_roughness_texture, false);
                m.normal = texture(src.normal_texture, false);
                m.occlusion = texture(src.occlusion_texture, false);
                m.emissive = texture(src.emissive_texture, true);

                if (!m.occlusion.valid && m.metallic_roughness.valid)
                {
                    const std::string &mr_name = m.metallic_roughness.embedded ? m.metallic_roughness.embedded->name
                                                                               : m.metallic_roughness.path;
                    if (mr_name.find("ORM") != std::string::npos || mr_name.find("orm") != std::string::npos)
                        m.occlusion = m.metallic_roughness;
                }

                model->materials.push_back(m);
            }
            // The cache is local to this import. Discard packing inputs that
            // no material references, retaining images shared with other slots.
            resolved.clear();
            auto &images = model->images;
            images.erase(std::remove_if(images.begin(), images.end(),
                [](const auto &image) { return image.use_count() == 1; }), images.end());
            if (model->materials.empty())
            {
                MaterialData fallback;
                fallback.name = "default";
                fallback.metallic_factor = 0.0f;
                fallback.roughness_factor = 0.7f;
                model->materials.push_back(fallback);
            }

            //--------------------------------------------------------------
            // Meshes (one MeshData per primitive)
            //--------------------------------------------------------------
            size_t morph_budget = 512u << 20;
            // Build a lookup from (mesh, primitive) to model mesh index
            std::vector<std::vector<int32_t>> mesh_primitive_map(data->meshes_count);

            for (cgltf_size mi = 0; mi < data->meshes_count; ++mi)
            {
                const cgltf_mesh &gmesh = data->meshes[mi];
                mesh_primitive_map[mi].resize(gmesh.primitives_count, -1);

                for (cgltf_size pi = 0; pi < gmesh.primitives_count; ++pi)
                {
                    const cgltf_primitive &prim = gmesh.primitives[pi];
                    const cgltf_accessor *pos_acc = findAttribute(prim, "POSITION");
                    if (!pos_acc || pos_acc->count == 0)
                    {
                        GEN_LOG_WARN("[glTF] mesh %zu primitive %zu has no POSITION - skipped", (size_t)mi, (size_t)pi);
                        continue;
                    }

                    const cgltf_accessor *nrm_acc = findAttribute(prim, "NORMAL");
                    const cgltf_accessor *tan_acc = findAttribute(prim, "TANGENT");
                    const cgltf_accessor *uv0_acc = findAttribute(prim, "TEXCOORD_0");
                    const cgltf_accessor *uv1_acc = findAttribute(prim, "TEXCOORD_1");
                    const cgltf_accessor *jnt_acc = findAttribute(prim, "JOINTS_0");
                    const cgltf_accessor *wgt_acc = findAttribute(prim, "WEIGHTS_0");

                    MeshData md;
                    md.name = gmesh.name && gmesh.name[0] ? gmesh.name : ("mesh_" + std::to_string(mi));
                    if (gmesh.primitives_count > 1) md.name += "_p" + std::to_string(pi);
                    if (pos_acc->count > (512u << 20) / sizeof(Vertex)) return nullptr;
                    md.vertices.resize(pos_acc->count);
                    md.has_normals = (nrm_acc != nullptr);
                    md.has_tangents = (tan_acc != nullptr);
                    md.has_uv1 = (uv1_acc != nullptr);
                    md.has_skin = (jnt_acc != nullptr && wgt_acc != nullptr);

                    for (cgltf_size v = 0; v < pos_acc->count; ++v)
                    {
                        Vertex &out = md.vertices[v];
                        cgltf_float p[3] = {0, 0, 0};
                        cgltf_accessor_read_float(pos_acc, v, p, 3);
                        out.position[0] = p[0]; out.position[1] = p[1]; out.position[2] = p[2];

                        if (nrm_acc)
                        {
                            cgltf_float n[3] = {0, 0, 1};
                            cgltf_accessor_read_float(nrm_acc, v, n, 3);
                            out.normal[0] = n[0]; out.normal[1] = n[1]; out.normal[2] = n[2];
                        }
                        if (tan_acc)
                        {
                            cgltf_float t[4] = {1, 0, 0, 1};
                            cgltf_accessor_read_float(tan_acc, v, t, 4);
                            out.tangent[0] = t[0]; out.tangent[1] = t[1]; out.tangent[2] = t[2]; out.tangent[3] = t[3];
                        }
                        if (uv0_acc)
                        {
                            cgltf_float uv[2] = {0, 0};
                            cgltf_accessor_read_float(uv0_acc, v, uv, 2);
                            out.uv0[0] = uv[0]; out.uv0[1] = uv[1];
                        }
                        if (uv1_acc)
                        {
                            cgltf_float uv[2] = {0, 0};
                            cgltf_accessor_read_float(uv1_acc, v, uv, 2);
                            out.uv1[0] = uv[0]; out.uv1[1] = uv[1];
                        }
                        if (jnt_acc && wgt_acc)
                        {
                            cgltf_float j[4] = {0, 0, 0, 0};
                            cgltf_float w[4] = {1, 0, 0, 0};
                            // JOINTS_0 may be stored as unsigned byte or short
                            if (jnt_acc->component_type == cgltf_component_type_r_8u ||
                                jnt_acc->component_type == cgltf_component_type_r_16u)
                            {
                                cgltf_uint ju[4] = {0, 0, 0, 0};
                                cgltf_accessor_read_uint(jnt_acc, v, ju, 4);
                                for (int k = 0; k < 4; ++k) j[k] = (float)ju[k];
                            }
                            else
                            {
                                cgltf_accessor_read_float(jnt_acc, v, j, 4);
                            }
                            cgltf_accessor_read_float(wgt_acc, v, w, 4);
                            for (int k = 0; k < 4; ++k)
                            {
                                out.joints[k] = j[k];
                                out.weights[k] = w[k];
                            }
                        }
                    }

                    // Indices
                    if (prim.has_draco_mesh_compression)
                    {
                        if (!decodeDracoPrimitive(prim, md))
                        {
                            GEN_LOG_ERROR("[glTF] invalid Draco geometry in %s (mesh %zu primitive %zu)", path.c_str(), mi, pi);
                            return nullptr;
                        }
                    }
                    else if (prim.indices && prim.indices->count > 0)
                    {
                        md.indices.resize(prim.indices->count);
                        for (cgltf_size k = 0; k < prim.indices->count; ++k)
                            md.indices[k] = (uint32_t)cgltf_accessor_read_index(prim.indices, k);
                    }
                    else
                    {
                        md.indices.resize(md.vertices.size());
                        for (size_t k = 0; k < md.indices.size(); ++k) md.indices[k] = (uint32_t)k;
                    }

                    // Every mesh pipeline is a triangle list. Expand strip/fan
                    // topology instead of interpreting their indices as triangles.
                    if (std::any_of(md.indices.begin(), md.indices.end(), [&](uint32_t i) { return i >= md.vertices.size(); }))
                        return nullptr;
                    if (!prim.has_draco_mesh_compression &&
                        (prim.type == cgltf_primitive_type_triangle_strip || prim.type == cgltf_primitive_type_triangle_fan))
                    {
                        std::vector<uint32_t> triangles;
                        for (size_t k = 2; k < md.indices.size(); ++k)
                        {
                            uint32_t a = prim.type == cgltf_primitive_type_triangle_fan ? md.indices[0] : md.indices[k - 2];
                            uint32_t b = md.indices[k - 1], c = md.indices[k];
                            if (prim.type == cgltf_primitive_type_triangle_strip && (k & 1)) std::swap(a, b);
                            if (a != b && b != c && a != c) triangles.insert(triangles.end(), {a, b, c});
                        }
                        md.indices = std::move(triangles);
                    }
                    else if (!prim.has_draco_mesh_compression && prim.type != cgltf_primitive_type_triangles)
                    {
                        GEN_LOG_WARN("[glTF] point/line primitive type %d skipped", (int)prim.type);
                        continue;
                    }
                    if (md.indices.empty()) continue;

                    if (!md.has_normals) md.computeNormals();
                    if (!md.has_tangents) md.computeTangents();
                    md.computeBounds();
                    for (size_t t = 0; t < prim.targets_count; ++t)
                    {
                        const auto &src = prim.targets[t];
                        MorphTarget target;
                        target.name = t < gmesh.target_names_count && gmesh.target_names[t]
                            ? gmesh.target_names[t] : "Target " + std::to_string(t);
                        for (size_t a = 0; a < src.attributes_count; ++a)
                        {
                            const auto &attr = src.attributes[a];
                            auto *stream = attr.type == cgltf_attribute_type_position ? &target.positions
                                         : attr.type == cgltf_attribute_type_normal ? &target.normals
                                         : attr.type == cgltf_attribute_type_tangent ? &target.tangents : nullptr;
                            if (!stream) continue;
                            const auto *acc = attr.data;
                            if (acc->type != cgltf_type_vec3 || acc->count != md.vertices.size() ||
                                acc->count > morph_budget / sizeof(Math::Vec3)) return nullptr;
                            morph_budget -= acc->count * sizeof(Math::Vec3);
                            stream->resize(acc->count);
                            for (size_t v = 0; v < acc->count; ++v)
                            {
                                float d[3];
                                if (!cgltf_accessor_read_float(acc, v, d, 3) ||
                                    !std::isfinite(d[0]) || !std::isfinite(d[1]) || !std::isfinite(d[2])) return nullptr;
                                (*stream)[v] = Math::Vec3(d);
                            }
                        }
                        md.morph_targets.push_back(std::move(target));
                        model->has_morph_targets = true;
                    }

                    if (prim.material)
                    {
                        cgltf_size mat_index = (cgltf_size)(prim.material - data->materials);
                        md.material_index = (int32_t)mat_index;
                    }
                    else
                    {
                        md.material_index = 0;
                    }

                    mesh_primitive_map[mi][pi] = (int32_t)model->meshes.size();
                    model->meshes.push_back(std::move(md));
                }
            }

            //--------------------------------------------------------------
            // Nodes
            //--------------------------------------------------------------
            model->nodes.resize(data->nodes_count);
            for (cgltf_size i = 0; i < data->nodes_count; ++i)
            {
                const cgltf_node &src = data->nodes[i]; // cgltf_data::nodes is a value array
                NodeData &n = model->nodes[i];
                n.name = src.name && src.name[0] ? src.name : ("node_" + std::to_string(i));
                n.local_transform = cgltfNodeMatrix(&src);
                n.local_pose = Math::Transform::fromMatrix(n.local_transform);
                n.skin_index = src.skin ? (int32_t)(src.skin - data->skins) : -1;
                for (cgltf_size c = 0; c < src.children_count; ++c)
                {
                    ptrdiff_t idx = src.children[c] - data->nodes;
                    n.children.push_back((int32_t)idx);
                    if (idx >= 0 && (size_t)idx < model->nodes.size()) model->nodes[(size_t)idx].parent = (int32_t)i;
                }
                if (src.mesh)
                {
                    if (src.mesh->primitives_count)
                    {
                        n.morph_weights.resize(src.mesh->primitives[0].targets_count, 0.f);
                        const float *weights = src.weights ? src.weights : src.mesh->weights;
                        if (weights) std::copy_n(weights, n.morph_weights.size(), n.morph_weights.begin());
                    }
                    ptrdiff_t mesh_idx = src.mesh - data->meshes;
                    if (mesh_idx >= 0 && (size_t)mesh_idx < mesh_primitive_map.size())
                    {
                        for (int32_t p : mesh_primitive_map[mesh_idx])
                            if (p >= 0) n.meshes.push_back(p);
                    }
                }
            }

            // Roots from the active scene (or scene 0).
            const cgltf_scene *scene = data->scene ? data->scene : (data->scenes_count ? &data->scenes[0] : nullptr);
            if (scene)
            {
                for (cgltf_size i = 0; i < scene->nodes_count; ++i)
                    model->root_nodes.push_back((int32_t)(scene->nodes[i] - data->nodes));
            }
            if (model->root_nodes.empty())
            {
                std::vector<bool> is_child(data->nodes_count, false);
                for (const auto &n : model->nodes)
                    for (int32_t c : n.children)
                        if (c >= 0 && (size_t)c < is_child.size()) is_child[c] = true;
                for (size_t i = 0; i < is_child.size(); ++i)
                    if (!is_child[i]) model->root_nodes.push_back((int32_t)i);
            }

            //--------------------------------------------------------------
            // Skins and inverse-bind matrices
            //--------------------------------------------------------------
            model->skins.reserve(data->skins_count);
            for (cgltf_size si = 0; si < data->skins_count; ++si)
            {
                const cgltf_skin &source = data->skins[si];
                SkinData skin;
                skin.name = source.name && source.name[0] ? source.name : "skin_" + std::to_string(si);
                skin.skeleton_root = source.skeleton ? (int32_t)(source.skeleton - data->nodes) : -1;
                bool valid = true;
                for (cgltf_size j = 0; j < source.joints_count; ++j)
                {
                    const ptrdiff_t node = source.joints[j] - data->nodes;
                    if (node < 0 || (size_t)node >= model->nodes.size())
                    {
                        GEN_LOG_WARN("[glTF] skin %zu contains an invalid joint node", (size_t)si);
                        valid = false;
                        break;
                    }
                    skin.joints.push_back((int32_t)node);
                }
                if (source.inverse_bind_matrices)
                {
                    if (source.inverse_bind_matrices->count < source.joints_count)
                    {
                        GEN_LOG_WARN("[glTF] skin %zu has too few inverse-bind matrices", (size_t)si);
                        valid = false;
                    }
                    for (cgltf_size j = 0; valid && j < source.joints_count; ++j)
                    {
                        cgltf_float values[16];
                        if (!cgltf_accessor_read_float(source.inverse_bind_matrices, j, values, 16))
                        {
                            valid = false;
                            break;
                        }
                        for (float value : values) valid = valid && std::isfinite(value);
                        skin.inverse_bind_matrices.emplace_back(values);
                    }
                }
                if (valid && !skin.joints.empty()) model->skins.push_back(std::move(skin));
                else model->skins.emplace_back(); // preserve NodeData::skin_index mapping
            }

            //--------------------------------------------------------------
            // Animation samplers and channels
            //--------------------------------------------------------------
            for (cgltf_size ai = 0; ai < data->animations_count; ++ai)
            {
                const cgltf_animation &source = data->animations[ai];
                auto clip = std::make_shared<Animation::AnimationClip>();
                clip->name = source.name && source.name[0] ? source.name : "animation_" + std::to_string(ai);
                clip->loop_mode = Animation::LoopMode::Repeat;
                cgltf_size extras_size = 0;
                if (cgltf_copy_extras_json(data, &source.extras, nullptr, &extras_size) == cgltf_result_success && extras_size > 1)
                {
                    std::string extras(extras_size + 1, '\0');
                    if (cgltf_copy_extras_json(data, &source.extras, extras.data(), &extras_size) == cgltf_result_success)
                    {
                        try
                        {
                            const auto json = nlohmann::json::parse(extras.c_str());
                            if (json.contains("loop") && !json["loop"].get<bool>()) clip->loop_mode = Animation::LoopMode::None;
                            if (json.value("loop_mode", "") == "pingpong") clip->loop_mode = Animation::LoopMode::PingPong;
                        }
                        catch (const std::exception &) { /* extras are optional metadata */ }
                    }
                }
                for (cgltf_size ci = 0; ci < source.channels_count; ++ci)
                {
                    const cgltf_animation_channel &channel = source.channels[ci];
                    if (!channel.target_node || !channel.sampler) continue;
                    const ptrdiff_t node = channel.target_node - data->nodes;
                    if (node < 0 || (size_t)node >= model->nodes.size()) continue;
                    const cgltf_animation_sampler &sampler = *channel.sampler;
                    if (!sampler.input || !sampler.output || sampler.input->count == 0) continue;
                    const bool cubic = sampler.interpolation == cgltf_interpolation_type_cubic_spline;
                    const uint32_t components = channel.target_path == cgltf_animation_path_type_rotation ? 4u : 3u;
                    if (sampler.output->count < sampler.input->count * (cubic ? 3u : 1u))
                    {
                        GEN_LOG_WARN("[glTF] animation '%s' has an undersized sampler output", clip->name.c_str());
                        continue;
                    }
                    Animation::AnimationTrack track;
                    track.node_index = (int32_t)node;
                    track.interpolation = sampler.interpolation == cgltf_interpolation_type_step ? Animation::Interpolation::Nearest
                        : cubic ? Animation::Interpolation::Cubic : Animation::Interpolation::Linear;
                    if (channel.target_path == cgltf_animation_path_type_weights)
                    {
                        // glTF interleaves all target weights at each key. Cubic
                        // keys are three vectors: incoming slope, value, outgoing slope.
                        const size_t count = model->nodes[node].morph_weights.size();
                        if (sampler.output->type != cgltf_type_scalar || !count) return nullptr;
                        std::vector<Animation::AnimationTrack> tracks(count, track);
                        for (size_t t = 0; t < count; ++t)
                            tracks[t].property = Animation::morphProperty(t);
                        for (size_t k = 0; k < sampler.input->count; ++k)
                        {
                            Animation::Keyframe key;
                            if (!cgltf_accessor_read_float(sampler.input, k, &key.time, 1) ||
                                !std::isfinite(key.time)) return nullptr;
                            clip->duration = std::max(clip->duration, key.time);
                            for (size_t t = 0; t < count; ++t)
                            {
                                float values[3] = {};
                                const size_t groups = cubic ? 3 : 1;
                                for (size_t g = 0; g < groups; ++g)
                                    if (!cgltf_accessor_read_float(sampler.output, (k * groups + g) * count + t,
                                                                   &values[g], 1) || !std::isfinite(values[g])) return nullptr;
                                key.value = values[cubic ? 1 : 0];
                                if (cubic) { key.in_tangent = values[0]; key.out_tangent = values[2]; }
                                tracks[t].keys.push_back(key);
                            }
                        }
                        for (auto &weight : tracks) clip->tracks.push_back(std::move(weight));
                        continue;
                    }
                    if (channel.target_path == cgltf_animation_path_type_translation) track.channel = Animation::Channel::Position;
                    else if (channel.target_path == cgltf_animation_path_type_rotation) track.channel = Animation::Channel::Rotation;
                    else if (channel.target_path == cgltf_animation_path_type_scale) track.channel = Animation::Channel::Scale;
                    else continue;
                    bool valid = true;
                    for (cgltf_size k = 0; k < sampler.input->count; ++k)
                    {
                        float time = 0.0f;
                        if (!cgltf_accessor_read_float(sampler.input, k, &time, 1) || !std::isfinite(time)) { valid = false; break; }
                        cgltf_float values[12] = {};
                        const cgltf_size output_index = k * (cubic ? 3u : 1u);
                        const bool read_ok = cubic
                            ? cgltf_accessor_read_float(sampler.output, output_index, values, components) &&
                              cgltf_accessor_read_float(sampler.output, output_index + 1, values + components, components) &&
                              cgltf_accessor_read_float(sampler.output, output_index + 2, values + components * 2, components)
                            : cgltf_accessor_read_float(sampler.output, output_index, values, components);
                        if (!read_ok) { valid = false; break; }
                        Animation::Keyframe key;
                        key.time = time;
                        auto make_value = [&](const cgltf_float *v, bool normalize_rotation) -> Animation::AnimationValue
                        {
                            if (components == 4)
                            {
                                Math::Quat q(v[0], v[1], v[2], v[3]);
                                return normalize_rotation ? q.normalized() : q;
                            }
                            return Math::Vec3(v[0], v[1], v[2]);
                        };
                        if (cubic)
                        {
                            key.in_tangent = make_value(values, false);
                            key.value = make_value(values + components, true);
                            key.out_tangent = make_value(values + components * 2, false);
                        }
                        else key.value = make_value(values, true);
                        clip->duration = std::max(clip->duration, time);
                        track.addKey(key);
                    }
                    if (valid && !track.keys.empty()) clip->tracks.push_back(std::move(track));
                }
                clip->sort();
                std::string validation_error;
                if (clip->validate(&validation_error)) model->animations.push_back(clip);
                else GEN_LOG_WARN("[glTF] skipped animation '%s': %s", clip->name.c_str(), validation_error.c_str());
            }

            GEN_LOG_INFO("[glTF] imported '%s': %zu meshes, %zu materials, %zu nodes, %zu roots, %zu skins, %zu clips",
                         model->name.c_str(), model->meshes.size(), model->materials.size(),
                         model->nodes.size(), model->root_nodes.size(), model->skins.size(), model->animations.size());

            if (model->meshes.empty())
            {
                GEN_LOG_ERROR("[glTF] %s contains no renderable primitives", path.c_str());
                return nullptr;
            }
            return model;
        }

    } // namespace ResourceIO
} // namespace Genesis
