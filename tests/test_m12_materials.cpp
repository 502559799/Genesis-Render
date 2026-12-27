// Shared Lit material inputs and live changes, exercised on each available RHI.
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"
#include "scene/scene_loader.hpp"
#include "renderer/shaders/generated/genesis_shaders_generated.h"

#include <chrono>
#include <filesystem>
#include <fstream>

using namespace Genesis;
using namespace gpu_test;

TEST(m12, material_defaults_clone_and_shared_block)
{
    Render::Material m;
    CHECK(!m.hasAdvancedLobes() && !m.isTransparent());
    CHECK_EQ(sizeof(Render::MaterialUBO), size_t(128));
    CHECK_NEAR(m.ior, 1.5f, 1e-6);
    m.clearcoat = .81f;
    m.clearcoat_roughness = .12f;
    m.transmission = .9f;
    m.ior = 1.33f;
    m.anisotropy = .7f;
    m.anisotropy_rotation = .76f;
    m.transmission_thickness = .42f;
    Render::Material clone;
    clone.copyFrom(m);
    CHECK(clone.isTransparent() && clone.blend == Render::MaterialBlend::Opaque);
    auto u = clone.buildUBO(Render::ShadingMode::CookTorrance);
    CHECK_NEAR(u.extra.y, .81f, 1e-6);
    CHECK_NEAR(u.extra.z, .12f, 1e-6);
    CHECK_NEAR(u.extra.w, .9f, 1e-6);
    CHECK_NEAR(u.color2.x, 1.33f, 1e-6);
    CHECK_NEAR(u.color2.y, .7f, 1e-6);
    CHECK_NEAR(u.color2.z, .76f, 1e-6);
    CHECK_NEAR(u.color2.w, .42f, 1e-6);
    clone.metallic = 1;
    CHECK(!clone.transmits());
    clone.metallic = 0;
    clone.blend = Render::MaterialBlend::Additive;
    CHECK(!clone.transmits());
    clone.blend = Render::MaterialBlend::Masked;
    CHECK(clone.transmits());
    CHECK_EQ(clone.buildUBO(Render::ShadingMode::CookTorrance).params1.y, 1.f);
    clone.shading = Render::MaterialShading::Cloth;
    clone.sheen = .62f;
    CHECK(!clone.hasAdvancedLobes() && !clone.isTransparent());
    CHECK_NEAR(clone.buildUBO(Render::ShadingMode::CookTorrance).extra.z, .62f, 1e-6);
    clone.shading = Render::MaterialShading::Subsurface;
    clone.thickness = .21f;
    CHECK_NEAR(clone.buildUBO(Render::ShadingMode::CookTorrance).color2.w, .21f, 1e-6);
    for (const char *name : {"scene/pbr_advanced.frag", "scene/pbr_transmission.frag"})
    {
        const auto *s = Shaders::findShader(name);
        CHECK_MSG(s && (!GENESIS_RHI_OPENGL || s->glsl_size) &&
                  (!(GENESIS_RHI_VULKAN || GENESIS_RHI_WEBGPU) || s->spirv_words) &&
                  (!GENESIS_RHI_METAL || s->msl_size) && (!GENESIS_RHI_WEBGPU || s->wgsl_size), name);
    }
}

TEST(m12, gltf_material_factors)
{
    const auto id = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto file = std::filesystem::temp_directory_path() / ("genesis_m12_" + std::to_string(id) + ".gltf");
    std::ofstream(file) << R"({
      "asset":{"version":"2.0"},
      "buffers":[{"byteLength":36,"uri":"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAA"}],
      "bufferViews":[{"buffer":0,"byteLength":36}],
      "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]}],
      "meshes":[{"primitives":[{"attributes":{"POSITION":0},"material":0}]}],
      "nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0,
      "materials":[{"extensions":{
        "KHR_materials_clearcoat":{"clearcoatFactor":0.8,"clearcoatRoughnessFactor":0.17},
        "KHR_materials_ior":{"ior":1.45},
        "KHR_materials_transmission":{"transmissionFactor":0.91},
        "KHR_materials_volume":{"thicknessFactor":0.23},
        "KHR_materials_anisotropy":{"anisotropyStrength":0.33,"anisotropyRotation":1.27}
      }},{}]
    })";
    auto model = ResourceIO::loadGltfModel(file.string());
    std::filesystem::remove(file);
    CHECK(model && model->materials.size() == 2);
    if (!model || model->materials.size() != 2) return;
    const auto &m = model->materials[0];
    CHECK_NEAR(m.clearcoat, .8f, 1e-6);
    CHECK_NEAR(m.clearcoat_roughness, .17f, 1e-6);
    CHECK_NEAR(m.ior, 1.45f, 1e-6);
    CHECK_NEAR(m.transmission, .91f, 1e-6);
    CHECK_NEAR(m.transmission_thickness, .23f, 1e-6);
    CHECK_NEAR(m.anisotropy, .33f, 1e-6);
    CHECK_NEAR(m.anisotropy_rotation, 1.27f, 1e-6);
    CHECK_EQ(model->materials[1].transmission, 0.f);
    CHECK_EQ(model->materials[1].ior, 1.5f);
}

TEST_GPU(m12, optics_and_background_reuse)
{
    TestEngine te;
    if (!te.init(480, 270)) return;
    auto result = Scene::loadFromFile(te.engine, assetPath("scenes/pbr_surface_lab.scene.json"), GENESIS_ASSET_DIR);
    CHECK_MSG(result.ok, result.error.c_str());
    if (!result.ok) return;
    auto &render = te.engine.render();
    auto &scene = render.scene();
    auto coat = scene.findMaterial("01 / Lacquer");
    auto sheet = scene.findMaterial("02 / Thin glass");
    auto low = scene.findMaterial("03 / Low IOR");
    auto crystal = scene.findMaterial("03 / Crystal");
    auto metal = scene.findMaterial("04 / Vertical");
    CHECK(coat && sheet && low && crystal && metal);
    if (!coat || !sheet || !low || !crystal || !metal) return;
    Image ref, frame;
    CHECK(te.capture(ref));
    CHECK(te.capture(ref));
    if (!ref.valid() || ref.width != 480 || ref.height != 270) { CHECK(false); return; }
    const auto draws = render.stats().draw_calls;
    CHECK_EQ(render.stats().transparent_items, 3u);
    // Count bright runs across the thin sheet, away from specular highlights.
    // Three background stripes must survive even at half resolution.
    auto stripes = [](const Image &image) {
        unsigned runs = 0;
        bool prev = false;
        for (unsigned x = 163; x < 218; ++x)
        {
            bool bright = image.luminance(x, 188) > .5f;
            if (bright && !prev) ++runs;
            prev = bright;
        }
        return runs;
    };
    CHECK_EQ(stripes(ref), 3u);
    auto changed = [&](float &parameter, float value) {
        float old = parameter;
        parameter = value;
        CHECK(te.capture(frame));
        CHECK(frame.meanAbsDifference(ref) > .00025f);
        parameter = old;
    };
    changed(coat->clearcoat, 0.f);
    changed(coat->clearcoat_roughness, .8f);
    changed(crystal->ior, 1.f);
    changed(crystal->transmission_thickness, 0.f);
    changed(metal->anisotropy, 0.f);
    changed(metal->anisotropy_rotation, 0.f);
    sheet->transmission = low->transmission = 0.f;
    CHECK(te.capture(frame));
    CHECK_EQ(render.stats().draw_calls, draws);
    CHECK_EQ(render.stats().transparent_items, 1u);
    CHECK(frame.valid() && frame.width == ref.width && frame.height == ref.height && stripes(frame) == 1u); // solid base colour, no background pattern
    crystal->transmission = 0.f;
    CHECK(te.capture(frame));
    CHECK_EQ(render.stats().draw_calls + 1u, draws);
    CHECK_EQ(render.stats().transparent_items, 0u);
    // Pass the scratch retention interval before re-enabling the glass.
    for (int i = 0; i < 5; ++i) CHECK(te.capture(frame));
    sheet->transmission = low->transmission = crystal->transmission = 1.f;
    CHECK(te.capture(frame));
    CHECK(frame.meanAbsDifference(ref) < .0001f);
    render.settings().framegraph = true;
    CHECK(te.capture(frame));
    CHECK(frame.meanAbsDifference(ref) < .002f);
}
