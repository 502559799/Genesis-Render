/*
 * Genesis Render - Asset Pipeline & Runtime Import Suite Tests
 *
 * Covers CPU & cross-backend GPU requirements for the Godot-inspired v8 Asset Pipeline:
 *   1. Two top-level categories: AnyFile vs EngineImportable + BOM/CRLF hook hygiene
 *   2. Image 7-way Import-As matrix (Texture2D / 2DArray / 3D / Cubemap / Atlas / Image / BitMap)
 *   3. Folder ignore (.gdignore) round-trip without deleting .import sidecars
 *   4. External sub-file dependency cascade (split .gltf + .bin in-place edit -> auto-reimport)
 *   5. Skeletal character (genesis_humanoid.glb) root_scale without double-scale/skinning distortion
 *   6. Audio fractional-second trim, mono downmix, resampling & AudioServer playback hook
 *   7. Batch multi-asset reimport isolation, default preset persistence & generated cache cleanup
 *   8. All 22 built-in scenes asset coverage audit (100% resolved, clean source tree)
 *   9. Multi-backend (GL / Vulkan / Metal / WebGPU) native Texture2DArray & Texture3D GPU readback,
 *      sRGB GPU format live toggle, and macOS /tmp <-> /private/tmp symlink alias hot-reload.
 */
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"

#include "animation/animation.hpp"
#include "animation/animation_system.hpp"
#include "animation/skeleton.hpp"
#include "assets/assets.hpp"
#include "audio/audio_server.hpp"
#include "engine/engine.hpp"
#include "renderer/render_scene.hpp"
#include "renderer/render_system.hpp"
#include "resource/resource_types.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <unistd.h>
#include <thread>
#include <chrono>
#include <vector>

using namespace Genesis;
using namespace Genesis::Assets;

namespace
{
    namespace fs = std::filesystem;

    struct TempSandbox
    {
        std::string symlink_dir; // intentionally under /tmp/... on macOS (symlink -> /private/tmp/...)
        std::string real_dir;

        explicit TempSandbox(const char *tag)
        {
            static uint32_t counter = 0;
            ++counter;
            symlink_dir = "/tmp/genesis_asset_test_" + std::string(tag) + "_" +
                          std::to_string((unsigned)getpid()) + "_" + std::to_string(counter);
            std::error_code ec;
            fs::remove_all(symlink_dir, ec);
            fs::create_directories(symlink_dir, ec);
            fs::path can = fs::weakly_canonical(fs::path(symlink_dir), ec);
            real_dir = ec ? symlink_dir : can.generic_string();
        }

        ~TempSandbox()
        {
            std::error_code ec;
            fs::remove_all(symlink_dir, ec);
        }

        std::string path(const std::string &rel) const
        {
            return ResourceIO::joinPath(symlink_dir, rel);
        }

        std::string realPath(const std::string &rel) const
        {
            return ResourceIO::joinPath(real_dir, rel);
        }
    };

    bool applyAssetSettings(AssetPipeline &pipe,
                            const std::string &path,
                            ImportResourceType type,
                            const nlohmann::json &params)
    {
        if (!pipe.setAssetImportType(path, type, false, false)) return false;
        return pipe.setImportParams(path, params, true);
    }

    void writeQuadrantPng(const std::string &dst_path, uint32_t side = 32)
    {
        fs::create_directories(fs::path(dst_path).parent_path());
        const uint32_t half = side / 2;
        std::vector<uint8_t> px((size_t)side * side * 4, 255);
        for (uint32_t y = 0; y < side; ++y)
        {
            for (uint32_t x = 0; x < side; ++x)
            {
                const uint32_t q = (y >= half ? 2u : 0u) + (x >= half ? 1u : 0u);
                uint8_t *p = &px[((size_t)y * side + x) * 4];
                if (q == 0) { p[0] = 230; p[1] = 45;  p[2] = 55;  p[3] = 255; } // Red
                if (q == 1) { p[0] = 45;  p[1] = 210; p[2] = 85;  p[3] = 255; } // Green
                if (q == 2) { p[0] = 50;  p[1] = 115; p[2] = 235; p[3] = 255; } // Blue
                if (q == 3) { p[0] = 240; p[1] = 205; p[2] = 45;  p[3] = 255; } // Yellow
            }
        }
        ResourceIO::writeImagePNG(dst_path, side, side, px.data());
    }

    void writeSineWav16(const std::string &dst_path, double seconds, uint32_t sample_rate = 44100, uint32_t channels = 2)
    {
        fs::create_directories(fs::path(dst_path).parent_path());
        const size_t frames = (size_t)std::llround(seconds * (double)sample_rate);
        std::vector<int16_t> pcm(frames * channels, 0);
        for (size_t f = 0; f < frames; ++f)
        {
            const double v = 0.6 * std::sin(2.0 * 3.14159265358979 * 440.0 * (double)f / (double)sample_rate);
            const int16_t s = (int16_t)std::lround(std::clamp(v, -1.0, 1.0) * 32767.0);
            for (uint32_t c = 0; c < channels; ++c)
                pcm[f * channels + c] = s;
        }
        std::string err;
        writePcm16WavFile(dst_path, pcm.data(), frames, channels, sample_rate, &err);
    }

    void writeSplitGltfTriangle(const std::string &gltf_path, const std::string &bin_path, float extent_x)
    {
        fs::create_directories(fs::path(gltf_path).parent_path());
        const float verts[9] = {
            -extent_x, 0.0f, 0.0f,
             extent_x, 0.0f, 0.0f,
             0.0f,     1.0f, 0.0f,
        };
        ResourceIO::writeFile(bin_path, verts, sizeof(verts));

        const std::string bin_filename = ResourceIO::pathFilename(bin_path);
        const std::string gltf_json =
            "{\n"
            "  \"asset\": { \"version\": \"2.0\" },\n"
            "  \"buffers\": [{ \"uri\": \"" + bin_filename + "\", \"byteLength\": 36 }],\n"
            "  \"bufferViews\": [{ \"buffer\": 0, \"byteOffset\": 0, \"byteLength\": 36 }],\n"
            "  \"accessors\": [{\n"
            "    \"bufferView\": 0,\n"
            "    \"componentType\": 5126,\n"
            "    \"count\": 3,\n"
            "    \"type\": \"VEC3\",\n"
            "    \"min\": [-100.0, -100.0, -100.0],\n"
            "    \"max\": [100.0, 100.0, 100.0]\n"
            "  }],\n"
            "  \"meshes\": [{ \"primitives\": [{ \"attributes\": { \"POSITION\": 0 } }] }],\n"
            "  \"nodes\": [{ \"mesh\": 0 }],\n"
            "  \"scenes\": [{ \"nodes\": [0] }],\n"
            "  \"scene\": 0\n"
            "}\n";
        ResourceIO::writeFile(gltf_path, gltf_json.data(), gltf_json.size());
    }

    Math::Vec3 computeRestMeshExtent(const ModelData &model)
    {
        Math::Vec3 mn(1e30f), mx(-1e30f);
        bool any = false;
        const auto placed = model.flattenNodes();
        if (!placed.empty())
        {
            for (const auto &pm : placed)
            {
                if (pm.mesh_index < 0 || (size_t)pm.mesh_index >= model.meshes.size()) continue;
                for (const Vertex &v : model.meshes[(size_t)pm.mesh_index].vertices)
                {
                    const Math::Vec3 lp(v.position[0], v.position[1], v.position[2]);
                    const Math::Vec3 wp = pm.transform.transformPoint(lp);
                    mn = Math::min(mn, wp);
                    mx = Math::max(mx, wp);
                    any = true;
                }
            }
        }
        else
        {
            for (const MeshData &m : model.meshes)
            {
                for (const Vertex &v : m.vertices)
                {
                    const Math::Vec3 lp(v.position[0], v.position[1], v.position[2]);
                    mn = Math::min(mn, lp);
                    mx = Math::max(mx, lp);
                    any = true;
                }
            }
        }
        return any ? (mx - mn) : Math::Vec3(0.0f);
    }

    // Evaluates actual engine ECS SkeletonSystem + AnimationClip pose skinning!
    Math::Vec3 computeAnimatedSkinnedExtent(const std::shared_ptr<ModelData> &model, float anim_time_sec)
    {
        ECS::World world;
        ECS::Entity ent = world.createEntity("skinned_test");
        world.addComponent<ECS::TransformComponent>(ent);
        ECS::MeshComponent mc;
        mc.model = model;
        world.addComponent<ECS::MeshComponent>(ent, mc);

        if (!Animation::SkeletonSystem::initializeSkeleton(world, ent))
            return computeRestMeshExtent(*model);

        auto *skel = world.getComponent<ECS::SkeletonComponent>(ent);
        if (!skel) return computeRestMeshExtent(*model);

        const Animation::AnimationClip *clip = nullptr;
        for (const auto &c : model->animations)
        {
            if (c && c->name == "Walk") { clip = c.get(); break; }
        }
        if (!clip && !model->animations.empty()) clip = model->animations.front().get();
        if (clip && anim_time_sec > 0.0f)
        {
            Animation::AnimationPose sampled = clip->sample(anim_time_sec, true);
            for (const auto &kv : sampled.nodes)
            {
                if (kv.first >= 0 && (size_t)kv.first < skel->local_poses.size())
                {
                    Math::Transform &dst = skel->local_poses[(size_t)kv.first];
                    const Animation::NodePose &np = kv.second;
                    if (np.mask & Animation::NodePose::PositionMask) dst.position = np.position;
                    if (np.mask & Animation::NodePose::RotationMask) dst.rotation = np.rotation;
                    if (np.mask & Animation::NodePose::ScaleMask) dst.scale = np.scale;
                }
            }
        }

        Animation::SkeletonSystem skel_sys;
        skel_sys.update(world, 0.0f);

        Math::Vec3 mn(1e30f), mx(-1e30f);
        bool any = false;
        for (const ECS::SkinnedMeshData &sm : skel->skinned_meshes)
        {
            // Transform model-node-space skinned vertices by node global_pose if unskinned, or directly if skinned
            const Math::Mat4 node_xf = (!sm.skinned && sm.node_index >= 0 && (size_t)sm.node_index < skel->global_poses.size())
                                           ? skel->global_poses[(size_t)sm.node_index]
                                           : Math::Mat4::identity();
            for (const Vertex &v : sm.vertices)
            {
                const Math::Vec3 p = node_xf.transformPoint(Math::Vec3(v.position[0], v.position[1], v.position[2]));
                mn = Math::min(mn, p);
                mx = Math::max(mx, p);
                any = true;
            }
        }
        return any ? (mx - mn) : Math::Vec3(0.0f);
    }
} // namespace

//==============================================================================
// 1. Categories (AnyFile vs EngineImportable) & UTF-8 BOM + CRLF Hook Hygiene
//==============================================================================
TEST(asset_pipeline, cold_mount_rejects_stale_text_artifact_even_with_matching_timestamp)
{
    TempSandbox sb("cold_text");
    const auto path = sb.path("controls.lua");
    const std::string original = "return 1\r\n", revised = "return 2\r\n";
    CHECK(ResourceIO::writeFile(path, original.data(), original.size()));
    const auto stamp = fs::last_write_time(path);
    AssetPipeline pipe;
    CHECK(pipe.initialize(sb.symlink_dir, false));
    CHECK(pipe.reimport("res://controls.lua"));
    pipe.shutdown();
    CHECK(pipe.initialize(sb.symlink_dir, false));
    auto *record = pipe.findAsset("res://controls.lua");
    CHECK(record && record->state == ImportState::UpToDate);
    pipe.shutdown();
    CHECK(ResourceIO::writeFile(path, revised.data(), revised.size()));
    fs::last_write_time(path, stamp);
    CHECK(pipe.initialize(sb.symlink_dir, false));
    record = pipe.findAsset("res://controls.lua");
    CHECK(record && record->state == ImportState::Dirty);
    std::string text;
    CHECK(pipe.loadText("res://controls.lua", text));
    CHECK_EQ(text, std::string("return 2\n"));
    CHECK(pipe.pollChanges(true).reimported == 1);
    CHECK(pipe.loadText("res://controls.lua", text));
    CHECK_EQ(text, std::string("return 2\n"));
}

TEST(asset_pipeline, categories_and_any_file_modes)
{
    TempSandbox sb("categories");

    // Unknown arbitrary file extension -> Category 1: AnyFile
    const std::string blob_path = sb.path("misc/payload.unknown_xyz");
    fs::create_directories(fs::path(blob_path).parent_path());
    const uint8_t raw_payload[6] = {0xDE, 0xAD, 0xBE, 0xEF, 0x42, 0x99};
    ResourceIO::writeFile(blob_path, raw_payload, sizeof(raw_payload));

    // Script with UTF-8 BOM and CRLF line endings -> Category 2: EngineImportable (ScriptAsset)
    const std::string lua_path = sb.path("scripts/bom_crlf.lua");
    fs::create_directories(fs::path(lua_path).parent_path());
    const std::string bom_crlf = "\xEF\xBB\xBF" "local a = 1\r\nlocal b = 2\r\n";
    ResourceIO::writeFile(lua_path, bom_crlf.data(), bom_crlf.size());

    // Image -> Category 2: EngineImportable (Texture2D)
    writeQuadrantPng(sb.path("textures/quad.png"), 16);

    AssetPipeline pipe;
    AssetPipelineConfig cfg;
    cfg.asset_root = sb.symlink_dir;
    cfg.install_io_hooks = true;
    CHECK(pipe.initialize(cfg));

    const AssetRecord *blob_rec = pipe.findAsset("res://misc/payload.unknown_xyz");
    const AssetRecord *lua_rec = pipe.findAsset("res://scripts/bom_crlf.lua");
    const AssetRecord *img_rec = pipe.findAsset("res://textures/quad.png");
    CHECK(blob_rec != nullptr);
    CHECK(lua_rec != nullptr);
    CHECK(img_rec != nullptr);

    if (blob_rec)
    {
        CHECK_EQ((int)blob_rec->major_class, (int)AssetMajorClass::AnyFile);
        CHECK_EQ((int)blob_rec->import_type, (int)ImportResourceType::Keep);
    }
    if (lua_rec)
    {
        CHECK_EQ((int)lua_rec->major_class, (int)AssetMajorClass::EngineImportable);
        CHECK_EQ((int)lua_rec->import_type, (int)ImportResourceType::ScriptAsset);
    }
    if (img_rec)
    {
        CHECK_EQ((int)img_rec->major_class, (int)AssetMajorClass::EngineImportable);
        CHECK_EQ((int)img_rec->import_type, (int)ImportResourceType::Texture2D);
    }

    // Even BEFORE any .import sidecar exists on disk, ResourceIO::readFileText must strip BOM and normalize CRLF!
    CHECK(lua_rec && !lua_rec->has_custom_sidecar);
    std::string clean_lua;
    CHECK(ResourceIO::readFileText(lua_path, clean_lua));
    CHECK_EQ(clean_lua, std::string("local a = 1\nlocal b = 2\n"));

    // Switch arbitrary file (.unknown_xyz) to RawBytes and import into .genesis/imported/*.graw
    CHECK(applyAssetSettings(pipe, "res://misc/payload.unknown_xyz", ImportResourceType::RawBytes,
                             builtInDefaultParams(ImportResourceType::RawBytes)));
    blob_rec = pipe.findAsset("res://misc/payload.unknown_xyz");
    CHECK(blob_rec != nullptr && blob_rec->has_custom_sidecar && blob_rec->state == ImportState::UpToDate);
    if (blob_rec) CHECK(ResourceIO::fileExists(blob_rec->artifact_path));

    std::vector<uint8_t> loaded_bytes;
    CHECK(ResourceIO::readFile(blob_path, loaded_bytes));
    CHECK_EQ(loaded_bytes.size(), sizeof(raw_payload));
    CHECK(std::memcmp(loaded_bytes.data(), raw_payload, sizeof(raw_payload)) == 0);

    // Switch arbitrary file to TextFile with BOM/CRLF normalization
    const std::string custom_txt_path = sb.path("misc/notes.custom_note");
    const std::string dirty_txt = "\xEF\xBB\xBF" "hello\r\nworld\r\n";
    ResourceIO::writeFile(custom_txt_path, dirty_txt.data(), dirty_txt.size());
    pipe.scan();
    CHECK(applyAssetSettings(pipe, "res://misc/notes.custom_note", ImportResourceType::TextFile,
                             builtInDefaultParams(ImportResourceType::TextFile)));
    std::string clean_note;
    CHECK(ResourceIO::readFileText(custom_txt_path, clean_note));
    CHECK_EQ(clean_note, std::string("hello\nworld\n"));

    pipe.shutdown();
}

//==============================================================================
// 2. Image 7-Way Import-As Matrix (Texture2D / 2DArray / 3D / Cube / Atlas / Image / BitMap)
//==============================================================================
TEST(asset_pipeline, image_seven_types_and_bitmap)
{
    TempSandbox sb("images7");
    const std::string tex_path = sb.path("textures/slices.png");
    writeQuadrantPng(tex_path, 32);

    const std::string mask_path = sb.path("textures/mask.png");
    {
        std::vector<uint8_t> m(16 * 16 * 4, 0);
        for (int y = 4; y < 12; ++y)
            for (int x = 4; x < 12; ++x)
            {
                uint8_t *p = &m[(y * 16 + x) * 4];
                p[0] = 255; p[1] = 255; p[2] = 255; p[3] = 255;
            }
        ResourceIO::writeImagePNG(mask_path, 16, 16, m.data());
    }

    AssetPipeline pipe;
    AssetPipelineConfig cfg;
    cfg.asset_root = sb.symlink_dir;
    cfg.install_io_hooks = true;
    CHECK(pipe.initialize(cfg));

    // (A) Texture2D: size_limit = 16, srgb = false, filter = Nearest(1) or check schema
    {
        nlohmann::json opts = builtInDefaultParams(ImportResourceType::Texture2D);
        opts["size_limit"] = 16;
        opts["srgb"] = false;
        opts["mipmaps"] = false;
        opts["filter"] = 0;
        opts["invert_color"] = true;
        CHECK(applyAssetSettings(pipe, "res://textures/slices.png", ImportResourceType::Texture2D, opts));

        auto img = ResourceIO::loadImage(tex_path, true);
        CHECK(img != nullptr);
        if (img)
        {
            CHECK_EQ(img->width, 16u);
            CHECK_EQ(img->height, 16u);
            CHECK_EQ(img->color_space_override, 0); // 0 = Linear, 1 = sRGB
            CHECK_EQ(img->mipmap_override, 0);
            CHECK(img->pixels[0] < 40 && img->pixels[1] > 190 && img->pixels[2] > 180);
        }
    }

    // (B) Texture2DArray: 2x2 slices -> 4 layers of 16x16
    {
        nlohmann::json opts = builtInDefaultParams(ImportResourceType::Texture2DArray);
        opts["h_slices"] = 2;
        opts["v_slices"] = 2;
        opts["srgb"] = true;
        CHECK(applyAssetSettings(pipe, "res://textures/slices.png", ImportResourceType::Texture2DArray, opts));

        const AssetRecord *rec = pipe.findAsset("res://textures/slices.png");
        CHECK(rec != nullptr && rec->import_type == ImportResourceType::Texture2DArray);

        GtexContainer c;
        CHECK(pipe.loadGtexContainer("res://textures/slices.png", c));
        CHECK_EQ((int)c.resource_type, (int)ImportResourceType::Texture2DArray);
        CHECK_EQ(c.layers, 4u);
        CHECK_EQ(c.width, 16u);
        CHECK_EQ(c.height, 16u);

        auto s0 = extractSliceAsImage(c, 0);
        auto s1 = extractSliceAsImage(c, 1);
        auto s2 = extractSliceAsImage(c, 2);
        auto s3 = extractSliceAsImage(c, 3);
        CHECK(s0 && s1 && s2 && s3);
        if (s0 && s1 && s2 && s3)
        {
            CHECK(s0->pixels[0] > 200 && s0->pixels[1] < 80);  // Red
            CHECK(s1->pixels[1] > 180 && s1->pixels[0] < 80);  // Green
            CHECK(s2->pixels[2] > 200 && s2->pixels[0] < 80);  // Blue
            CHECK(s3->pixels[0] > 200 && s3->pixels[1] > 180); // Yellow
        }

        // Sampling via ResourceIO::loadImage MUST NOT silently overwrite import_type back to Texture2D!
        auto fallback2d = ResourceIO::loadImage(tex_path, true);
        CHECK(fallback2d != nullptr);
        if (fallback2d) CHECK_EQ(fallback2d->slice_count, 4u);
        rec = pipe.findAsset("res://textures/slices.png");
        CHECK(rec != nullptr);
        if (rec) CHECK_EQ((int)rec->import_type, (int)ImportResourceType::Texture2DArray);
    }

    // (C) Texture3D: 2x2 volume slices -> depth = 4
    {
        nlohmann::json opts = builtInDefaultParams(ImportResourceType::Texture3D);
        opts["h_slices"] = 2;
        opts["v_slices"] = 2;
        CHECK(applyAssetSettings(pipe, "res://textures/slices.png", ImportResourceType::Texture3D, opts));
        GtexContainer c;
        CHECK(pipe.loadGtexContainer("res://textures/slices.png", c));
        CHECK_EQ((int)c.resource_type, (int)ImportResourceType::Texture3D);
        CHECK_EQ(c.layers, 4u);
    }

    // (D) Cubemap: 6 faces
    {
        nlohmann::json opts = builtInDefaultParams(ImportResourceType::Cubemap);
        opts["face_size"] = 16;
        CHECK(applyAssetSettings(pipe, "res://textures/slices.png", ImportResourceType::Cubemap, opts));
        GtexContainer c;
        CHECK(pipe.loadGtexContainer("res://textures/slices.png", c));
        CHECK_EQ((int)c.resource_type, (int)ImportResourceType::Cubemap);
        CHECK_EQ(c.layers, 6u);
        CHECK_EQ(c.width, 16u);
    }

    // (E) AtlasTexture: crop bottom-right yellow quadrant (16,16,16,16)
    {
        nlohmann::json opts = builtInDefaultParams(ImportResourceType::AtlasTexture);
        opts["region_x"] = 16;
        opts["region_y"] = 16;
        opts["region_w"] = 16;
        opts["region_h"] = 16;
        CHECK(applyAssetSettings(pipe, "res://textures/slices.png", ImportResourceType::AtlasTexture, opts));
        auto cropped = ResourceIO::loadImage(tex_path, true);
        CHECK(cropped != nullptr);
        if (cropped)
        {
            CHECK_EQ(cropped->width, 16u);
            CHECK_EQ(cropped->height, 16u);
            CHECK(cropped->pixels[0] > 200 && cropped->pixels[1] > 180 && cropped->pixels[2] < 80);
        }
    }

    // (F) Image (CPU raw/grayscale conversion)
    {
        nlohmann::json opts = builtInDefaultParams(ImportResourceType::Image);
        opts["force_grayscale"] = true;
        CHECK(applyAssetSettings(pipe, "res://textures/slices.png", ImportResourceType::Image, opts));
        auto gray = ResourceIO::loadImage(tex_path, true);
        CHECK(gray != nullptr);
        if (gray)
        {
            CHECK_EQ(gray->pixels[0], gray->pixels[1]);
            CHECK_EQ(gray->pixels[1], gray->pixels[2]);
        }
    }

    // (G) BitMap: 1-bit packed occupancy mask (8x8 solid center inside 16x16 -> 64 true bits)
    {
        nlohmann::json opts = builtInDefaultParams(ImportResourceType::BitMap);
        opts["channel"] = 0; // Alpha
        opts["threshold"] = 0.5f;
        CHECK(applyAssetSettings(pipe, "res://textures/mask.png", ImportResourceType::BitMap, opts));
        BitMapData bm;
        CHECK(pipe.loadBitMap("res://textures/mask.png", bm));
        CHECK_EQ(bm.width, 16u);
        CHECK_EQ(bm.height, 16u);
        CHECK_EQ(bm.trueBitCount(), 64u);
        CHECK(!bm.getBit(0, 0));
        CHECK(bm.getBit(8, 8));
    }

    pipe.shutdown();
}

//==============================================================================
// 3. Folder Ignore (.gdignore) Preserves Custom .import Sidecars on Round-Trip
//==============================================================================
TEST(asset_pipeline, ignore_folder_preserves_sidecars)
{
    TempSandbox sb("gdignore");
    const std::string icon_path = sb.path("experimental/icon.png");
    writeQuadrantPng(icon_path, 32);

    AssetPipeline pipe;
    AssetPipelineConfig cfg;
    cfg.asset_root = sb.symlink_dir;
    cfg.install_io_hooks = false;
    CHECK(pipe.initialize(cfg));

    nlohmann::json custom_opts = builtInDefaultParams(ImportResourceType::Texture2D);
    custom_opts["size_limit"] = 4;
    CHECK(applyAssetSettings(pipe, "res://experimental/icon.png", ImportResourceType::Texture2D, custom_opts));

    const std::string sidecar_file = icon_path + ".import";
    CHECK(ResourceIO::fileExists(sidecar_file));

    // Ignore folder -> creates .gdignore, hides asset from index, MUST NOT delete icon.png.import!
    CHECK(pipe.setFolderIgnored("experimental", true, true));
    pipe.pollChanges();
    CHECK(pipe.findAsset("res://experimental/icon.png") == nullptr);
    CHECK(ResourceIO::fileExists(sidecar_file));

    // Unignore folder -> asset returns with custom size_limit == 4 intact!
    CHECK(pipe.setFolderIgnored("experimental", false, true));
    const AssetRecord *restored = pipe.findAsset("res://experimental/icon.png");
    CHECK(restored != nullptr);
    if (restored)
    {
        CHECK(restored->has_custom_sidecar);
        CHECK_EQ(restored->params.value("size_limit", 0), 4);
    }

    pipe.shutdown();
}

//==============================================================================
// 4. External Sub-File Dependency Cascade (.gltf + .bin in-place edit)
//==============================================================================
TEST(asset_pipeline, external_gltf_bin_dependency_cascade)
{
    TempSandbox sb("cascade");
    const std::string gltf_path = sb.path("models/tri.gltf");
    const std::string bin_path = sb.path("models/tri.bin");
    writeSplitGltfTriangle(gltf_path, bin_path, 1.0f);

    AssetPipeline pipe;
    AssetPipelineConfig cfg;
    cfg.asset_root = sb.symlink_dir;
    cfg.install_io_hooks = true;
    CHECK(pipe.initialize(cfg));

    // Import parent glTF so its dependency graph (tri.gltf <- tri.bin) is recorded
    CHECK(pipe.reimport("res://models/tri.gltf"));
    auto m1 = ResourceIO::loadModel(gltf_path);
    CHECK(m1 != nullptr && !m1->meshes.empty());
    if (m1 && !m1->meshes.empty())
    {
        CHECK_NEAR(m1->meshes[0].bounds.maxPoint.x, 1.0f, 1e-3f);
    }

    // Overwrite ONLY tri.bin in-place (exact same 36-byte size, within same millisecond!)
    const float new_verts[9] = {
        -3.5f, 0.0f, 0.0f,
         3.5f, 0.0f, 0.0f,
         0.0f, 1.0f, 0.0f,
    };
    ResourceIO::writeFile(bin_path, new_verts, sizeof(new_verts));

    const PollSummary ps = pipe.pollChanges();
    CHECK(ps.modified >= 1);
    CHECK(ps.cascaded >= 1);
    CHECK(ps.reimported >= 1);

    auto m2 = ResourceIO::loadModel(gltf_path);
    CHECK(m2 != nullptr && !m2->meshes.empty());
    if (m2 && !m2->meshes.empty())
    {
        CHECK_NEAR(m2->meshes[0].bounds.maxPoint.x, 3.5f, 1e-3f);
    }

    pipe.shutdown();
}

//==============================================================================
// 5. Skeletal Character (genesis_humanoid.glb) root_scale Without Skinning Collapse
//==============================================================================
TEST(asset_pipeline, skeletal_humanoid_root_scale_no_distortion)
{
    const std::string src_humanoid = ResourceIO::joinPath(GENESIS_ASSET_DIR, "models/genesis_humanoid.glb");
    if (!ResourceIO::fileExists(src_humanoid))
    {
        SKIP("genesis_humanoid.glb not present");
    }

    TempSandbox sb("humanoid");
    const std::string dst_humanoid = sb.path("models/genesis_humanoid.glb");
    fs::create_directories(fs::path(dst_humanoid).parent_path());
    fs::copy_file(src_humanoid, dst_humanoid);

    AssetPipeline pipe;
    AssetPipelineConfig cfg;
    cfg.asset_root = sb.symlink_dir;
    cfg.install_io_hooks = true;
    CHECK(pipe.initialize(cfg));

    // Baseline 1.0x
    auto model_1x = ResourceIO::loadModel(dst_humanoid);
    CHECK(model_1x != nullptr);
    if (!model_1x) return;
    CHECK(!model_1x->skins.empty());
    CHECK(!model_1x->animations.empty());

    const Math::Vec3 rest_1x = computeRestMeshExtent(*model_1x);
    const Math::Vec3 bind_skin_1x = computeAnimatedSkinnedExtent(model_1x, 0.0f);
    const Math::Vec3 anim_skin_1x = computeAnimatedSkinnedExtent(model_1x, 0.35f);
    CHECK(rest_1x.y > 0.5f);
    CHECK(anim_skin_1x.y > 0.5f);

    // Apply root_scale = 0.25 and verify rest hierarchy, bind skinning AND animated skinning scale cleanly by 0.25x!
    nlohmann::json opts = builtInDefaultParams(ImportResourceType::Scene3D);
    opts["root_scale"] = 0.25f;
    opts["import_animations"] = true;
    CHECK(applyAssetSettings(pipe, "res://models/genesis_humanoid.glb", ImportResourceType::Scene3D, opts));

    auto model_q = ResourceIO::loadModel(dst_humanoid);
    CHECK(model_q != nullptr);
    if (model_q)
    {
        const Math::Vec3 rest_q = computeRestMeshExtent(*model_q);
        const Math::Vec3 bind_skin_q = computeAnimatedSkinnedExtent(model_q, 0.0f);
        const Math::Vec3 anim_skin_q = computeAnimatedSkinnedExtent(model_q, 0.35f);

        CHECK_NEAR(rest_q.x, rest_1x.x * 0.25f, 1e-3f);
        CHECK_NEAR(rest_q.y, rest_1x.y * 0.25f, 1e-3f);
        CHECK_NEAR(rest_q.z, rest_1x.z * 0.25f, 1e-3f);

        CHECK_NEAR(bind_skin_q.x, bind_skin_1x.x * 0.25f, 2e-3f);
        CHECK_NEAR(bind_skin_q.y, bind_skin_1x.y * 0.25f, 2e-3f);
        CHECK_NEAR(bind_skin_q.z, bind_skin_1x.z * 0.25f, 2e-3f);

        CHECK_NEAR(anim_skin_q.x, anim_skin_1x.x * 0.25f, 2e-3f);
        CHECK_NEAR(anim_skin_q.y, anim_skin_1x.y * 0.25f, 2e-3f);
        CHECK_NEAR(anim_skin_q.z, anim_skin_1x.z * 0.25f, 2e-3f);
    }

    // Disable animations via import parameter
    opts["import_animations"] = false;
    CHECK(applyAssetSettings(pipe, "res://models/genesis_humanoid.glb", ImportResourceType::Scene3D, opts));
    auto model_no_anim = ResourceIO::loadModel(dst_humanoid);
    CHECK(model_no_anim != nullptr && model_no_anim->animations.empty());

    pipe.shutdown();
}

//==============================================================================
// 6. Audio Fractional Trim, Mono/Resample, Batch Isolation & Default Presets
//==============================================================================
TEST(asset_pipeline, audio_fractional_trim_resample_and_batch_defaults)
{
    TempSandbox sb("audio_batch");
    const std::string wav_path = sb.path("audio/tone.wav");
    writeSineWav16(wav_path, 1.0, 44100, 2);
    writeQuadrantPng(sb.path("textures/a.png"), 32);
    writeQuadrantPng(sb.path("textures/b.png"), 32);
    writeQuadrantPng(sb.path("textures/c.png"), 32);

    Audio::AudioServer audio;
    Audio::AudioServerConfig acfg;
    acfg.deterministic = true;
    acfg.open_output_device = false;
    acfg.sample_rate = 48000;
    CHECK(audio.initialize(acfg));

    AssetPipeline pipe;
    AssetPipelineConfig cfg;
    cfg.asset_root = sb.symlink_dir;
    cfg.install_io_hooks = true;
    CHECK(pipe.initialize(cfg));
    audio.setStreamLoadHook([&](const std::string &p, std::string *e) {
        return pipe.loadImportedAudioStream(p, e);
    });

    // Fractional trim: 0.00s -> 0.25s at 22050 Hz mono Forward loop
    nlohmann::json aopts = builtInDefaultParams(ImportResourceType::AudioStream);
    aopts["trim_begin_sec"] = 0.0f;
    aopts["trim_end_sec"] = 0.25f;
    aopts["force_mono"] = true;
    aopts["sample_rate"] = 22050;
    aopts["loop_mode"] = 1; // Forward
    CHECK(applyAssetSettings(pipe, "res://audio/tone.wav", ImportResourceType::AudioStream, aopts));

    std::string err;
    auto stream = audio.loadStream(wav_path, true, &err);
    CHECK_MSG(stream != nullptr, err);
    if (stream)
    {
        CHECK_EQ(stream->channels(), 1u);
        CHECK_EQ(stream->sampleRate(), 22050u);
        CHECK_NEAR(stream->lengthSeconds(), 0.25, 0.015);
        CHECK(stream->defaultLoop());

        Audio::VoiceId vid = audio.play(stream);
        CHECK(vid != Audio::kInvalidVoiceId);
        std::vector<Audio::StereoFrame> mixed;
        audio.stepDeterministic(0.05, &mixed);
        float peak = 0.0f;
        for (const auto &f : mixed) peak = std::max(peak, std::fabs(f.left));
        CHECK(peak > 0.1f);
    }

    // Batch reimport ONLY a.png and b.png -> c.png must keep import_generation == 0!
    CHECK_EQ(pipe.reimportAssets({"res://textures/a.png", "res://textures/b.png"}), 2u);
    const AssetRecord *ra = pipe.findAsset("res://textures/a.png");
    const AssetRecord *rb = pipe.findAsset("res://textures/b.png");
    const AssetRecord *rc = pipe.findAsset("res://textures/c.png");
    CHECK(ra && ra->import_generation == 1);
    CHECK(rb && rb->import_generation == 1);
    CHECK(rc && rc->import_generation == 0);

    // Default import preset persistence: set default Texture2D size_limit = 8
    nlohmann::json def_tex = pipe.getDefaultImportParams(ImportResourceType::Texture2D);
    def_tex["size_limit"] = 8;
    CHECK(pipe.setDefaultImportParams(ImportResourceType::Texture2D, def_tex, true));

    writeQuadrantPng(sb.path("textures/new_arrival.png"), 32);
    pipe.scan();
    const AssetRecord *rnew = pipe.findAsset("res://textures/new_arrival.png");
    CHECK(rnew != nullptr);
    if (rnew) CHECK_EQ(rnew->params.value("size_limit", 0), 8);

    // Clean all generated files removes .genesis/imported/* without deleting .import sidecars
    CHECK(pipe.listGeneratedFiles().size() >= 3);
    CHECK(pipe.cleanAllGeneratedFiles() >= 3);
    CHECK_EQ(pipe.listGeneratedFiles().size(), 0u);
    CHECK(ResourceIO::fileExists(wav_path + ".import"));

    audio.setStreamLoadHook(nullptr);
    pipe.shutdown();
    audio.shutdown();
}

//==============================================================================
// 7. All 22 Built-In Scenes Asset Coverage Audit (Read-Only on Repo Assets)
//==============================================================================
TEST(asset_pipeline, all_22_builtin_scenes_coverage_audit)
{
    AssetPipeline pipe;
    AssetPipelineConfig cfg;
    cfg.asset_root = GENESIS_ASSET_DIR;
    cfg.auto_reimport = false;
    cfg.install_io_hooks = false;
    CHECK(pipe.initialize(cfg));
    CHECK(pipe.assetCount() >= 30);

    const auto reports = pipe.auditAllScenes();
    CHECK_EQ(reports.size(), 24u);
    for (const auto &rep : reports)
    {
        CHECK_MSG(rep.all_passed, "Scene coverage failed for: " + rep.scene_id);
        CHECK_EQ(rep.existing_assets, rep.total_assets);
    }

    pipe.shutdown();
}

//==============================================================================
// 8. Cross-Backend GPU Test: Native Texture2DArray & Texture3D Upload + Slice Readback
//==============================================================================
TEST_GPU(asset_pipeline_gpu, multi_layer_tex2d_array_and_tex3d_upload_readback)
{
    TempSandbox sb("gpu_layers");
    const std::string tex_path = sb.path("textures/slices.png");
    writeQuadrantPng(tex_path, 32);

    gpu_test::TestEngine te;
    if (!te.init(64, 64))
    {
        SKIP("Backend unavailable");
    }

    AssetPipeline pipe;
    AssetPipelineConfig cfg;
    cfg.asset_root = sb.symlink_dir;
    cfg.install_io_hooks = false;
    CHECK(pipe.initialize(cfg));

    auto verifyFourSlices = [&](RHI::RHITexture *gpu_tex, RHI::TextureType expected_type)
    {
        CHECK(gpu_tex != nullptr);
        if (!gpu_tex) return;
        CHECK_EQ((int)gpu_tex->desc().type, (int)expected_type);
        CHECK_EQ(gpu_tex->width(), 16u);
        CHECK_EQ(gpu_tex->height(), 16u);

        std::vector<uint8_t> s0, s1, s2, s3;
        CHECK(readbackGpuTextureSlice(te.engine.device(), gpu_tex, 0, s0));
        CHECK(readbackGpuTextureSlice(te.engine.device(), gpu_tex, 1, s1));
        CHECK(readbackGpuTextureSlice(te.engine.device(), gpu_tex, 2, s2));
        CHECK(readbackGpuTextureSlice(te.engine.device(), gpu_tex, 3, s3));

        if (s0.size() >= 4 && s1.size() >= 4 && s2.size() >= 4 && s3.size() >= 4)
        {
            CHECK(s0[0] > 200 && s0[1] < 80  && s0[2] < 80);  // Slice 0: Red
            CHECK(s1[0] < 80  && s1[1] > 180 && s1[2] < 110); // Slice 1: Green
            CHECK(s2[0] < 80  && s2[1] < 140 && s2[2] > 200); // Slice 2: Blue
            CHECK(s3[0] > 200 && s3[1] > 180 && s3[2] < 80);  // Slice 3: Yellow
        }
        te.engine.device()->waitIdle();
        te.engine.device()->destroyTexture(gpu_tex);
    };

    // 1) Native Texture2DArray (array_layers = 4)
    {
        nlohmann::json opts = builtInDefaultParams(ImportResourceType::Texture2DArray);
        opts["h_slices"] = 2;
        opts["v_slices"] = 2;
        opts["srgb"] = false;
        CHECK(applyAssetSettings(pipe, "res://textures/slices.png", ImportResourceType::Texture2DArray, opts));
        RHI::RHITexture *arr_tex = pipe.createGpuTexture(te.engine.device(), "res://textures/slices.png", "ut_tex2d_array");
        verifyFourSlices(arr_tex, RHI::TextureType::Tex2D);
    }

    // 2) Native Texture3D (depth = 4)
    {
        nlohmann::json opts = builtInDefaultParams(ImportResourceType::Texture3D);
        opts["h_slices"] = 2;
        opts["v_slices"] = 2;
        opts["srgb"] = false;
        CHECK(applyAssetSettings(pipe, "res://textures/slices.png", ImportResourceType::Texture3D, opts));
        RHI::RHITexture *vol_tex = pipe.createGpuTexture(te.engine.device(), "res://textures/slices.png", "ut_tex3d");
        verifyFourSlices(vol_tex, RHI::TextureType::Tex3D);
    }

    pipe.shutdown();
}

//==============================================================================
// 9. Cross-Backend GPU Test: sRGB GPU Format Toggle & /tmp <-> /private/tmp Symlink Hot-Reload
//==============================================================================
TEST_GPU(asset_pipeline_gpu, srgb_toggle_and_symlink_alias_live_reload)
{
    TempSandbox sb("gpu_hotreload");
    const std::string symlink_tex = sb.path("textures/albedo.png");
    const std::string real_tex = sb.realPath("textures/albedo.png");
    writeQuadrantPng(symlink_tex, 32);

    const std::string src_box = ResourceIO::joinPath(GENESIS_ASSET_DIR, "models/BoxTextured.glb");
    const std::string dst_box = sb.path("models/BoxTextured.glb");
    if (ResourceIO::fileExists(src_box))
    {
        fs::create_directories(fs::path(dst_box).parent_path());
        fs::copy_file(src_box, dst_box);
    }

    Engine engine;
    EngineConfig ecfg;
    ecfg.app_name = "genesis-asset-hotreload";
    ecfg.asset_dir = sb.symlink_dir; // Engine initialized via /tmp/... symlink path
    ecfg.width = 64;
    ecfg.height = 64;
    ecfg.backend = gpu_test::g_backend;
    ecfg.headless = true;
    ecfg.enable_ui = false;
    ecfg.enable_script = false;
    ecfg.vsync = false;
    if (!engine.initialize(ecfg))
    {
        SKIP("Engine backend unavailable");
    }

    Render::RenderScene &sc = engine.render().scene();
    Render::MaterialPtr mat = sc.createMaterial("SymlinkMat");
    // Bind material texture via /tmp/... symlink path (auto-acquires GPU texture via TextureCache)
    CHECK(mat->setTexture(Render::TextureSlot::BaseColor, symlink_tex));
    RHI::RHITexture *initial_gpu_tex = mat->slots[(size_t)Render::TextureSlot::BaseColor].texture.texture;
    CHECK(initial_gpu_tex != nullptr);
    if (initial_gpu_tex)
    {
        CHECK_EQ(initial_gpu_tex->width(), 32u);
        CHECK_EQ((int)initial_gpu_tex->format(), (int)RHI::PixelFormat::RGBA8_SRGB);
    }

    ECS::Entity box_entity = ECS::nullEntity();
    Math::Vec3 initial_ext(0.0f);
    if (ResourceIO::fileExists(dst_box))
    {
        box_entity = engine.spawnModel(dst_box, Math::Vec3(0.0f), 1.0f, "LiveBox");
        if (auto *mc = engine.world().getComponent<ECS::MeshComponent>(box_entity))
        {
            CHECK(mc->model != nullptr);
            if (mc->model) initial_ext = computeRestMeshExtent(*mc->model);
        }
    }

    // Reimport texture via /private/tmp/... canonical physical alias with srgb=false & size_limit=8!
    nlohmann::json opts = builtInDefaultParams(ImportResourceType::Texture2D);
    opts["srgb"] = false;
    opts["size_limit"] = 8;
    opts["mipmaps"] = false;
    CHECK(applyAssetSettings(engine.assets(), real_tex, ImportResourceType::Texture2D, opts));

    RHI::RHITexture *reloaded_gpu_tex = mat->slots[(size_t)Render::TextureSlot::BaseColor].texture.texture;
    CHECK(reloaded_gpu_tex != nullptr);
    if (reloaded_gpu_tex)
    {
        CHECK_EQ(reloaded_gpu_tex->width(), 8u);
        CHECK_EQ(reloaded_gpu_tex->height(), 8u);
        CHECK_EQ((int)reloaded_gpu_tex->format(), (int)RHI::PixelFormat::RGBA8_UNORM);
    }

    // Reimport 3D model with root_scale = 2.5 and verify live ECS entity updates its GPU mesh!
    if (box_entity.valid() && initial_ext.x > 0.0f)
    {
        nlohmann::json mopts = builtInDefaultParams(ImportResourceType::Scene3D);
        mopts["root_scale"] = 2.5f;
        CHECK(applyAssetSettings(engine.assets(), "res://models/BoxTextured.glb", ImportResourceType::Scene3D, mopts));
        if (auto *mc = engine.world().getComponent<ECS::MeshComponent>(box_entity))
        {
            CHECK(mc->model != nullptr);
            if (mc->model)
            {
                const Math::Vec3 ext = computeRestMeshExtent(*mc->model);
                CHECK_NEAR(ext.x, initial_ext.x * 2.5f, 1e-2f);
            }
        }
    }

    engine.shutdown();
}

TEST(asset_pipeline, mount_root_and_external_file)
{
    TempSandbox root_a("mount_root_a");
    TempSandbox root_b("mount_root_b");
    TempSandbox ext_dir("external_pick");

    const std::string tex_a = root_a.path("alpha.png");
    const std::string tex_b = root_b.path("packs/beta.png");
    const std::string ext_file = ext_dir.path("outside_pick.png");

    writeQuadrantPng(tex_a, 16);
    writeQuadrantPng(tex_b, 24);
    writeQuadrantPng(ext_file, 16);

    AssetPipeline pipe;
    CHECK(pipe.initialize(root_a.symlink_dir, false));
    CHECK_EQ(pipe.initialAssetRoot(), pipe.assetRoot());
    CHECK(pipe.findAsset("res://alpha.png") != nullptr);

    size_t listener_hits = 0;
    std::string last_reimported_vpath;
    pipe.addReimportListener([&](const AssetRecord &r) {
        ++listener_hits;
        last_reimported_vpath = r.virtual_path;
    });

    // 1. Hot-mount a brand new directory as res:// and verify listener survival
    CHECK(pipe.mountRoot(root_b.symlink_dir));
    CHECK(ResourceIO::samePhysicalFile(pipe.initialAssetRoot(), root_a.symlink_dir));
    CHECK(ResourceIO::samePhysicalFile(pipe.assetRoot(), root_b.symlink_dir));
    CHECK(pipe.findAsset("res://alpha.png") == nullptr);
    CHECK(pipe.findAsset("res://packs/beta.png") != nullptr);

    CHECK(pipe.reimport("res://packs/beta.png"));
    CHECK_EQ(listener_hits, (size_t)1);
    CHECK_EQ(last_reimported_vpath, std::string("res://packs/beta.png"));

    // 2. Select an external file outside res:// in-place (`ext://...`)
    std::string err;
    const std::string ext_vpath = pipe.registerExternalFile(ext_file, false, "", &err);
    CHECK(!ext_vpath.empty());
    CHECK(ext_vpath.rfind("ext://", 0) == 0);
    CHECK(pipe.findAsset(ext_vpath) != nullptr);

    nlohmann::json inv_opts = builtInDefaultParams(ImportResourceType::Texture2D);
    inv_opts["invert_color"] = true;
    inv_opts["mipmaps"] = false;
    CHECK(applyAssetSettings(pipe, ext_vpath, ImportResourceType::Texture2D, inv_opts));
    CHECK_EQ(listener_hits, (size_t)2);

    std::shared_ptr<ImageData> ext_img = pipe.loadImportedImage(ext_vpath);
    CHECK(ext_img != nullptr);
    if (ext_img && ext_img->pixels.size() >= 4)
    {
        // Top-left quadrant (230, 45, 55) inverted -> (25, 210, 200)
        CHECK_EQ(ext_img->pixels[0], (uint8_t)25);
        CHECK_EQ(ext_img->pixels[1], (uint8_t)210);
        CHECK_EQ(ext_img->pixels[2], (uint8_t)200);
    }

    // 3. Copy external file into a subfolder of current res://
    const std::string copied_vpath = pipe.registerExternalFile(ext_file, true, "packs", &err);
    CHECK_EQ(copied_vpath, std::string("res://packs/outside_pick.png"));
    CHECK(pipe.findAsset("res://packs/outside_pick.png") != nullptr);

    // 4. Reset back to initialAssetRoot()
    CHECK(pipe.mountRoot(pipe.initialAssetRoot()));
    CHECK(pipe.findAsset("res://alpha.png") != nullptr);

    pipe.shutdown();
}

TEST(asset_pipeline, background_poll_keeps_directory_snapshots_and_dispatches_on_owner)
{
    TempSandbox a("snapshot"), b("snapshot_remount");
    const auto path = a.path("script.lua");
    CHECK(ResourceIO::writeFile(path, "x=1", 3));
    AssetPipeline pipe;
    CHECK(pipe.initialize(a.symlink_dir, false));
    auto hasDir = [&](const char *name) {
        const auto dirs = pipe.listDirectories(false);
        return std::find(dirs.begin(), dirs.end(), name) != dirs.end();
    };
    fs::create_directories(a.path("empty"));
    CHECK(!hasDir("empty")); // UI reads the last completed snapshot.
    pipe.scan();
    CHECK(hasDir("empty"));
    const auto owner = std::this_thread::get_id();
    int hits = 0;
    pipe.addReimportListener([&](const AssetRecord &rec) {
        CHECK(std::this_thread::get_id() == owner);
        CHECK_EQ(rec.virtual_path, std::string("res://script.lua"));
        ++hits;
    });
    const auto old = fs::last_write_time(path);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(ResourceIO::writeFile(path, "x=2", 3));
    fs::last_write_time(path, old);
    fs::remove(a.path("empty"));
    fs::create_directories(a.path("added"));
    pipe.update(1.f);
    for (int i = 0; i < 1000 && !hits; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        pipe.update(0);
    }
    CHECK_EQ(hits, 1);
    CHECK(!hasDir("empty") && hasDir("added"));
    pipe.update(1.f);
    CHECK(pipe.mountRoot(b.symlink_dir));
    for (int i = 0; i < 50; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        pipe.update(0);
    }
    CHECK(!hasDir("added") && !pipe.hasAsset("res://script.lua"));
    CHECK_EQ(hits, 1);
}
