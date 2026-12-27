#include "test_framework.hpp"
#include "test_gpu_utils.hpp"
#include "assets/asset_importers.hpp"
#include "assets/asset_pipeline.hpp"
#include "resource/ktx2.hpp"
#include "scene/scene_loader.hpp"
#if GENESIS_RHI_VULKAN
#include "rhi/vulkan/vk_backend.hpp"
#endif

#include <chrono>
#include <filesystem>
#include <fstream>

using namespace Genesis;
using namespace Genesis::Render;

namespace
{
    using F = RHI::PixelFormat;
    using Ktx2::Bytes;

    Bytes sample(const std::string &name)
    {
        Bytes file;
        CHECK(ResourceIO::readFileDirect(gpu_test::assetPath("textures/" + name + ".ktx2"), file));
        return file;
    }

    void put(Bytes &file, size_t offset, uint32_t value)
    {
        for (int i = 0; i < 4; ++i) file.at(offset + i) = uint8_t(value >> (i * 8));
    }

    // Wrap a real transcoded level as a single-level GPU-native KTX2.
    Bytes nativeLevel(const Ktx2::Texture &tex, uint32_t vk)
    {
        const auto b = RHI::pixelBlock(tex.format);
        const auto size = RHI::textureLevelBytes(tex.format, tex.width, tex.height);
        const bool alpha = vk == 152;
        const bool astc = vk >= 157;
        const unsigned start = alpha ? 176 : 160;
        Bytes file{0xab,0x4b,0x54,0x58,0x20,0x32,0x30,0xbb,13,10,26,10};
        file.resize(start);
        put(file, 12, vk);
        put(file, 16, 1);
        put(file, 20, tex.width);
        put(file, 24, tex.height);
        put(file, 36, 1);
        put(file, 40, 1);
        put(file, 48, 104);
        put(file, 52, alpha ? 60 : 44);
        put(file, 80, start);
        put(file, 88, uint32_t(size));
        put(file, 96, uint32_t(size));
        put(file, 104, alpha ? 60 : 44);
        file[112] = 2;
        file[114] = alpha ? 56 : 40;
        file[116] = astc ? 162 : 161;
        file[117] = 1;
        file[118] = 2;
        file[120] = file[121] = uint8_t(b.side - 1);
        file[124] = uint8_t(b.bytes);
        file[134] = astc ? 127 : 63;
        file[135] = astc ? 0 : alpha ? 15 : 2;
        put(file, 144, ~0u);
        if (alpha)
        {
            file[148] = 64;
            file[150] = 63;
            file[151] = 2;
            put(file, 160, ~0u);
        }
        file.insert(file.end(), tex.data.begin(), tex.data.begin() + size);
        return file;
    }
}

TEST(m21, basis_targets_native_blocks_and_fallback)
{
    CHECK_EQ(RHI::textureLevelBytes(F::ASTC_6x6_UNORM, 7, 13), 96u);
    CHECK_EQ(RHI::textureLevelBytes(F::ASTC_8x8_SRGB, 1, 1), 16u);
    CHECK_EQ(RHI::textureLevelBytes(F::ETC2_RGB8_SRGB, 1, 1), 8u);
    RHI::DeviceInfo caps;
    caps.supports_astc_ldr = caps.supports_etc2 = true;
    caps.backend = RHI::BackendType::WebGPU;
    CHECK(!caps.supportsTexture2D(F::ASTC_6x6_UNORM, 512, 512));
    RHI::TextureDesc desc;
    desc.format = F::ASTC_4x4_SRGB;
    desc.width = desc.height = 64;
    CHECK(caps.supportsCompressedTexture(desc));
    desc.generate_mipmaps = true;
    CHECK(!caps.supportsCompressedTexture(desc));
    struct Case { const char *name; F format; uint32_t vk; size_t bytes; };
    for (auto &item : {Case{"uv_gradient.etc1s", F::ETC2_RGB8_SRGB, 148, 174776},
                       Case{"particle_soft.etc1s", F::ETC2_RGBA8_SRGB, 152, 5488},
                       Case{"uv_gradient.uastc", F::ASTC_4x4_SRGB, 158, 349552}})
    {
        auto file = sample(item.name);
        Ktx2::Texture tex, raw, cpu;
        std::string error;
        CHECK_MSG(Ktx2::prepare(file, caps, -1, tex, error), error.c_str());
        if (tex.data.empty()) continue;
        CHECK(tex.format == item.format);
        CHECK_EQ(tex.data.size(), item.bytes);
        CHECK(Ktx2::prepare(file, {}, 0, cpu, error));
        CHECK(cpu.format == F::RGBA8_UNORM && cpu.levels == tex.levels);
        auto native = nativeLevel(tex, item.vk);
        CHECK(Ktx2::prepare(native, caps, -1, raw, error));
        CHECK(raw.format == item.format && raw.levels == 1);
        CHECK(std::equal(raw.data.begin(), raw.data.end(), tex.data.begin()));
        auto rgba = Ktx2::preview(native, "native");
        CHECK(rgba && rgba->pixels.size() == size_t(tex.width) * tex.height * 4);
        if (!rgba || cpu.data.empty()) continue;
        double diff = 0;
        for (size_t i = 0; i < rgba->pixels.size(); ++i)
            diff += std::abs(int(rgba->pixels[i]) - int(cpu.data[i]));
        CHECK(diff / rgba->pixels.size() < 2.0);
        if (item.vk == 152)
        {
            CHECK(rgba->pixels[3] < 16 && rgba->pixels[4 * (32 * 64 + 32) + 3] > 200);
            auto astc = caps;
            astc.supports_etc2 = false;
            CHECK(Ktx2::prepare(file, astc, 1, raw, error) && raw.format == F::ASTC_4x4_SRGB);
        }
        if (item.vk == 158)
        {
            auto etc = caps;
            etc.supports_astc_ldr = false;
            CHECK(Ktx2::prepare(file, etc, 0, raw, error) && raw.format == F::ETC2_RGB8_UNORM);
        }
    }
}

TEST(m21, native_astc_partial_edges_and_metadata)
{
    for (auto vk : {166u, 172u})
    {
        Ktx2::Texture tex, result;
        tex.format = vk == 166 ? F::ASTC_6x6_SRGB : F::ASTC_8x8_SRGB;
        tex.width = RHI::pixelBlock(tex.format).side + 1;
        tex.height = 3;
        // Two LDR void-extent blocks. Only the first column of green is visible.
        tex.data = {0xfc,0xfd,255,255,255,255,255,255, 255,255,0,0,0,0,255,255,
                    0xfc,0xfd,255,255,255,255,255,255, 0,0,255,255,0,0,255,255};
        auto file = nativeLevel(tex, vk);
        std::string error;
        RHI::DeviceInfo caps;
        caps.backend = RHI::BackendType::Metal;
        caps.supports_astc_ldr = true;
        CHECK(Ktx2::prepare(file, caps, -1, result, error) && result.data == tex.data);
        caps.backend = RHI::BackendType::WebGPU;
        CHECK(Ktx2::prepare(file, caps, -1, result, error) && result.format == F::RGBA8_SRGB);
        CHECK_EQ(result.data.size(), tex.width * tex.height * 4);
        for (uint32_t y = 0; y < tex.height && !result.data.empty(); ++y)
        {
            const auto *row = result.data.data() + y * tex.width * 4;
            CHECK(row[0] == 255 && row[1] == 0);
            CHECK(row[tex.width * 4 - 4] == 0 && row[tex.width * 4 - 3] == 255);
        }
    }
    namespace fs = std::filesystem;
    const auto tmp = fs::temp_directory_path() / ("ktx2-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    Assets::AssetRecord record;
    record.uid = "test";
    record.source_path = gpu_test::assetPath("textures/uv_gradient.uastc.ktx2");
    record.import_type = Assets::defaultImportTypeForPath(record.source_path);
    auto imported = Assets::executeAssetImport(record, GENESIS_ASSET_DIR, tmp.string());
    CHECK(imported.ok && !imported.gtex && fs::exists(tmp / "test.gmeta.json"));
    CHECK(imported.metadata["codec"] == "Basis UASTC" && imported.metadata["levels"] == 10);
    fs::remove(tmp / "test.gmeta.json");
    fs::remove(tmp);
}

TEST(m21, constrained_mips_match_full_transcode)
{
    for (const auto *name : {"uv_gradient.etc1s", "uv_gradient.uastc"})
    {
        auto file = sample(name);
        for (bool compressed : {false, true})
        {
            RHI::DeviceInfo caps;
            caps.supports_astc_ldr = caps.supports_etc2 = compressed;
            Ktx2::Texture full, partial;
            std::string error;
            CHECK(Ktx2::prepare(file, caps, -1, full, error));
            if (full.data.empty()) continue;
            const auto budget = RHI::textureMipBytes(full.format, 128, 128, 8);
            CHECK(Ktx2::prepare(file, caps, -1, partial, error, budget));
            CHECK(partial.first_level == 2 && partial.width == 128 && partial.height == 128 && partial.levels == 8);
            CHECK(partial.format == full.format && partial.data.size() == budget);
            CHECK(partial.data.size() == budget && budget <= full.data.size() &&
                  std::equal(partial.data.rbegin(), partial.data.rend(), full.data.rbegin()));
            CHECK(Ktx2::prepare(file, caps, -1, partial, error, budget - 1) && partial.first_level == 3);
            caps.max_texture_size = 128;
            CHECK(Ktx2::prepare(file, caps, -1, partial, error) && partial.first_level == 2);
            CHECK(!Ktx2::prepare(file, caps, -1, partial, error, 1) && partial.data.empty());
            auto broken = file;
            put(broken, 80, 0); // Even an unused top level must pass validation.
            CHECK(!Ktx2::prepare(broken, caps, -1, partial, error));
        }
    }
}

TEST(m21, webgpu_budget_rechecks_base_alignment)
{
    RHI::DeviceInfo caps;
    caps.backend = RHI::BackendType::WebGPU;
    caps.supports_astc_ldr = caps.supports_etc2 = true;
    for (auto name : {"uv_gradient.etc1s", "uv_gradient.uastc"})
    {
        auto file = sample(name);
        Ktx2::Texture full, small;
        std::string error;
        CHECK(Ktx2::prepare(file, {}, 1, full, error));
        // Neither compressed format fits a 4x4 chain in 20 bytes. WebGPU
        // requires an uncompressed base at 2x2 and 1x1.
        CHECK(Ktx2::prepare(file, caps, 1, small, error, 20));
        CHECK(small.format == F::RGBA8_SRGB && small.width == 2 && small.levels == 2);
        CHECK(small.data.size() == 20 && full.data.size() >= 20 &&
              std::equal(small.data.rbegin(), small.data.rend(), full.data.rbegin()));
        CHECK(Ktx2::prepare(file, caps, 0, small, error, 19) && small.width == 1 &&
              small.data.size() == 4 && small.format == F::RGBA8_UNORM);
        CHECK(!Ktx2::prepare(file, caps, 1, small, error, 3) && small.data.empty());
    }
}

TEST(m21, reject_invalid_ranges_and_unsupported_dimensions)
{
    auto file = sample("uv_gradient.uastc");
    Ktx2::Info info;
    std::string error;
    for (size_t pos : {12, 24, 28, 32, 36, 40, 44, 48, 52, 56, 64, 80, 84, 88, 96, 104})
    {
        auto bad = file;
        put(bad, pos, ~0u);
        CHECK(!Ktx2::inspect(bad, info, error) && !error.empty());
    }
    auto bad = file;
    put(bad, 80, 320); // DFD overlap
    CHECK(!Ktx2::inspect(bad, info, error));
    file.pop_back();
    CHECK(!Ktx2::inspect(file, info, error));
    file.resize(79);
    CHECK(!Ktx2::inspect(file, info, error));
}

TEST(m21, gltf_basisu_buffer_view_precedes_fallback)
{
    namespace fs = std::filesystem;
    auto base = fs::temp_directory_path() / ("m21-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    auto bin = base.string() + ".bin", gltf = base.string() + ".gltf";
    auto file = sample("particle_soft.etc1s");
    std::ofstream(bin, std::ios::binary).write(reinterpret_cast<const char *>(file.data()), file.size());
    std::ofstream(gltf) << R"({"asset":{"version":"2.0"},"extensionsUsed":["KHR_texture_basisu"],
        "buffers":[{"byteLength":)" << file.size() << R"(,"uri":")" << fs::path(bin).filename().string() << R"("}],
        "bufferViews":[{"buffer":0,"byteLength":)" << file.size() << R"(}],
        "images":[{"uri":"fallback.png"},{"bufferView":0,"mimeType":"image/ktx2"}],
        "textures":[{"source":0,"extensions":{"KHR_texture_basisu":{"source":1}}}],
        "materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0},"metallicRoughnessTexture":{"index":0}}}],
        "accessors":[{"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[0,0,0]}],
        "meshes":[{"primitives":[{"attributes":{"POSITION":0},"material":0}]}],
        "nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0})";
    auto model = ResourceIO::loadGltfModel(gltf);
    fs::remove(gltf);
    fs::remove(bin);
    CHECK(model && !model->materials.empty());
    if (!model || model->materials.empty()) return;
    auto &m = model->materials.front();
    CHECK(m.base_color.ktx2 && *m.base_color.ktx2 == file && !m.base_color.embedded);
    CHECK(m.base_color.srgb && !m.metallic_roughness.srgb && m.base_color.ktx2 == m.metallic_roughness.ktx2);
}

#if GENESIS_RHI_VULKAN
TEST_GPU(m21, retry_only_before_submission)
{
    if (gpu_test::g_backend != RHI::BackendType::Vulkan) return;
    // Reject the first texture, then its smaller successor's staging buffer.
    // Use a real Vulkan upload for the remaining mip chain.
    struct LimitedDevice : RHI::VkDeviceRHI
    {
        int attempts = 0, releases = 0, buffers = 0, submissions = 0;
        bool armed = false, lost = false;
        const void *source = nullptr;
        uint64_t bytes = 0;
        bool deviceLost() const override { return lost || VkDeviceRHI::deviceLost(); }
        RHI::RHITexture *createTexture(const RHI::TextureDesc &d) override
        {
            if (armed && (++attempts == 1 || lost)) return nullptr;
            return VkDeviceRHI::createTexture(d);
        }
        void destroyTexture(RHI::RHITexture *texture) override
        {
            if (armed) ++releases;
            VkDeviceRHI::destroyTexture(texture);
        }
        RHI::RHIBuffer *createBuffer(const RHI::BufferDesc &d) override
        {
            if (!armed) return VkDeviceRHI::createBuffer(d);
            if (++buffers == 1) return nullptr;
            source = d.initial_data;
            bytes = d.initial_data_size;
            return VkDeviceRHI::createBuffer(d);
        }
        void submitImmediate(void (*record)(RHI::RHICommandBuffer *, void *), void *data) override
        {
            if (armed) ++submissions;
            VkDeviceRHI::submitImmediate(record, data);
        }
    } device;
    RHI::DeviceDesc desc;
    desc.backend = RHI::BackendType::Vulkan;
    desc.headless = true;
    const bool initialized = device.initialize(desc);
    CHECK(initialized);
    if (!initialized) return;
    Ktx2::Texture tex;
    std::string error;
    CHECK(Ktx2::prepare(sample("uv_gradient.uastc"), device.info(), 1, tex, error));
    if (tex.data.empty()) return;
    device.armed = true;
    auto *texture = Ktx2::upload(device, tex, "retry");
    CHECK(texture && texture->width() == 128 && texture->mipLevels() == 8);
    CHECK(device.attempts == 3 && device.buffers == 2 && device.releases == 1);
    const auto size = RHI::textureMipBytes(tex.format, 128, 128, 8);
    CHECK(device.bytes == size && device.source == tex.data.data() + tex.data.size() - size);
    CHECK(device.submissions == 1 && !device.deviceLost());
    if (texture) device.destroyTexture(texture);
    device.lost = true;
    CHECK(!Ktx2::upload(device, tex, "lost"));
    CHECK(device.attempts == 4 && device.buffers == 2 && device.submissions == 1);
}
#endif

TEST_GPU(m21, texture_lab_residency_pixels_and_reload)
{
    gpu_test::TestEngine te;
    if (!te.init(640, 360)) return;
    auto result = Scene::loadFromFile(te.engine, gpu_test::assetPath("scenes/texture_lab.scene.json"), GENESIS_ASSET_DIR);
    CHECK_MSG(result.ok, result.error.c_str());
    if (!result.ok) return;
    auto &render = te.engine.render();
    auto &cache = render.scene().textures();
    const auto &caps = render.device()->info();
    gpu_test::Image compressed, reloaded, reference;
    CHECK(te.capture(compressed));
    CHECK(compressed.averageLuminance() > .15f && compressed.averageLuminance() < .8f);
    auto path = gpu_test::assetPath("textures/uv_gradient.uastc.ktx2");
    auto &ap = te.engine.assets();
    CHECK(ap.getAssetImportType(path) == Assets::ImportResourceType::Ktx2);
    auto preview = ap.loadImportedImage(path);
    CHECK(preview && preview->width == 512 && preview->pixels.size() == 512 * 512 * 4);
    Ktx2::Texture reduced;
    std::string error;
    CHECK(Ktx2::prepare(sample("uv_gradient.uastc"), caps, 1, reduced, error, 65536));
    auto *small = Ktx2::upload(*render.device(), reduced, "budget-ktx2");
    CHECK(small && small->width() == reduced.width && small->width() < 512 && small->mipLevels() == reduced.levels);
    if (small) render.device()->destroyTexture(small);
    auto *direct = ap.createGpuTexture(render.device(), path, "direct-ktx2");
    CHECK(direct && direct->mipLevels() == 10 && RHI::pixelFormatIsSRGB(direct->format()));
    if (direct) render.device()->destroyTexture(direct);
    TextureRef embedded;
    embedded.ktx2 = std::make_shared<Bytes>(sample("particle_soft.etc1s"));
    embedded.valid = true;
    auto particle = cache.acquire(embedded, true);
    CHECK(particle.ktx_codec && particle.texture && particle.texture->mipLevels() == 7);
    CHECK(particle.texture == cache.acquire(embedded, true).texture);
    CHECK(particle.texture != cache.acquire(embedded, false).texture);
    if (caps.supports_etc2 && particle.texture) CHECK(particle.texture->format() == F::ETC2_RGBA8_SRGB);
    CHECK(render.reloadImportedTexture(path) == 1);
    CHECK(te.capture(reloaded));
    CHECK_EQ(reloaded.maxAbsDifference(compressed), 0.f);
    for (std::string name : {"ETC1S Gradient", "UASTC Gradient", "ETC1S Ridge", "UASTC Ridge"})
    {
        auto mat = render.scene().findMaterial(name);
        CHECK(mat);
        if (!mat) continue;
        auto tex = mat->slots[size_t(TextureSlot::BaseColor)].texture;
        CHECK(tex.texture && tex.ktx_codec);
        if (!tex.texture || !tex.ktx_codec) continue;
        const bool gradient = name.find("Gradient") != std::string::npos;
        const bool astc = caps.supports_astc_ldr && (name.front() == 'U' || !caps.supports_etc2);
        auto expected = astc ? F::ASTC_4x4_SRGB : caps.supports_etc2 ? F::ETC2_RGB8_SRGB : F::RGBA8_SRGB;
        CHECK(tex.texture->format() == expected);
        CHECK_EQ(tex.texture->mipLevels(), gradient ? 10u : 11u);
        const auto before = cache.gpuBytes();
        CHECK(cache.acquirePath(tex.key, true).texture == tex.texture);
        CHECK_EQ(cache.gpuBytes(), before);
        auto linear = cache.acquirePath(tex.key, false);
        CHECK(linear.texture && linear.texture != tex.texture && !RHI::pixelFormatIsSRGB(linear.texture->format()));
        uint64_t bytes = 0;
        for (uint32_t i = 0; i < tex.texture->mipLevels(); ++i)
            bytes += RHI::textureLevelBytes(expected, std::max(1u, tex.width >> i), std::max(1u, tex.height >> i));
        CHECK_EQ(cache.gpuBytes() - before, bytes);
        std::printf("[M21] %s %s %s %llu bytes\n", RHI::backendTypeName(caps.backend), name.c_str(),
                    RHI::pixelFormatName(tex.texture->format()), (unsigned long long)bytes);
        CHECK(mat->setTexture(TextureSlot::BaseColor, gpu_test::assetPath(gradient ? "textures/uv_gradient.png" : "textures/valley/ridge.png")));
    }
    CHECK(te.capture(reference));
    auto diff = compressed.meanAbsDifference(reference);
    std::printf("[M21] %s frame MAE %.6f\n", RHI::backendTypeName(caps.backend), diff);
    CHECK(diff > .00001f && diff < .008f);
}
