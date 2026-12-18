#include "test_gpu_utils.hpp"
#include "game/ui_layout.hpp"
#include "scene/scene_loader.hpp"
#include "resource/virtual_texture_source.hpp"
#include <chrono>
#include <thread>
#include <filesystem>
#include <cstring>

using namespace Genesis;
using namespace gpu_test;

namespace
{
    void saveCapture(const Image &image, const std::string &mode)
    {
        if (const char *dir = std::getenv("GENESIS_P24_CAPTURE_DIR"))
        {
            std::filesystem::create_directories(dir);
            const auto name = std::string(dir) + "/" + RHI::backendTypeName(g_backend) + "_" + mode + ".png";
            CHECK(ResourceIO::writeImagePNG(name, image.width, image.height, image.rgba.data()));
        }
    }

    void click(Engine &engine, const char *id)
    {
        auto &world = engine.world();
        auto *l = world.getComponent<ECS::UILayoutComponent>(Game::findUIEntity(world, id));
        CHECK(l && l->clip_rect.z > 0 && l->clip_rect.w > 0);
        if (!l)
            return;
        float x = l->clip_rect.x + l->clip_rect.z * 0.5f, y = l->clip_rect.y + l->clip_rect.w * 0.5f;
        engine.input().injectMouseMove(x, y);
        engine.input().injectMouseButton(0, true, x, y);
        CHECK(engine.tick());
        engine.input().injectMouseButton(0, false, x, y);
        CHECK(engine.tick());
    }
} // namespace

TEST(p24_atlas, index_integrity_and_independent_pages)
{
    namespace fs = std::filesystem;
    GVT::Source src;
    const auto path = assetPath("textures/estuary.gvt");
    CHECK(src.open(path));
    CHECK_EQ(src.grid, 32u);
    CHECK_EQ(src.entries.size(), 1365u);
    if (src.entries.size() != 1365)
        return;
    const auto root = src.read(0);
    CHECK_EQ(root.size(), GVT::PageBytes);
    CHECK(src.read(1365).empty());
    auto left = src.read(GVT::base(32)), right = src.read(GVT::base(32) + 1);
    CHECK(left.size() == GVT::PageBytes && right.size() == GVT::PageBytes);
    if (left.size() != GVT::PageBytes || right.size() != GVT::PageBytes)
        return;
    for (unsigned y = 0; y < 128; ++y)
        CHECK(std::memcmp(left.data() + (y * 128 + 126) * 4, right.data() + y * 128 * 4, 8) == 0);

    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto temp = fs::temp_directory_path() / ("gvt_" + std::to_string(stamp) + ".gvt");
    fs::copy_file(path, temp);
    {
        std::fstream out(temp, std::ios::in | std::ios::out | std::ios::binary);
        out.seekp(src.entries.back().offset);
        out.put(0);
    }
    GVT::Source corrupt;
    CHECK(corrupt.open(temp.string()));
    CHECK(corrupt.read(1364).empty());
    CHECK(corrupt.read(0) == root);
    corrupt.file.close();
    fs::resize_file(temp, fs::file_size(temp) - 1);
    CHECK(!corrupt.open(temp.string()));
    corrupt.file.close();
    {
        std::ofstream out(temp, std::ios::binary);
        out.write("GVT1bad-grid", 12);
    }
    CHECK(!corrupt.open(temp.string()));
    corrupt.file.close();
    fs::remove(temp);
}

TEST_GPU(p24_atlas, visible_pages_fallback_eviction_and_reload)
{
    TestEngine te;
    if (!te.init(960, 540, false, true))
        return;
    auto &engine = te.engine;
    auto &rs = engine.render();
    auto &s = rs.settings();
    auto scene = Scene::loadFromFile(engine, assetPath("scenes/p24_atlas.scene.json"), GENESIS_ASSET_DIR);
    CHECK_MSG(scene.ok, scene.error.c_str());
    if (!scene.ok)
        return;
    const auto &v = rs.stats().streaming;
    auto step = [&] {
        CHECK(engine.tick());
        CHECK(v.resident <= v.capacity);
        CHECK(v.uploaded <= s.vt_budget);
        CHECK(v.upload_bytes <= v.uploaded * 65536u + 16384u);
        CHECK_EQ(v.failed, 0u);
    };
    auto settle = [&] {
        step();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        while (v.pending && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            step();
        }
        CHECK_EQ(v.pending, 0u);
        step();
        CHECK_EQ(v.upload_bytes, 0u);
    };
    auto capture = [&](const char *name) {
        Image image;
        CHECK(te.capture(image));
        saveCapture(image, name);
        if (image.valid())
            std::fill_n(image.rgba.begin(), image.width * 120 * 4, 0);
        CHECK(image.averageLuminance() > .08f && image.averageLuminance() < .8f);
        return image;
    };
    step();
    CHECK_EQ(s.vt_budget, 2u);
    CHECK(v.pending > 0 && v.resident >= 1 && v.resident <= 3);
    settle();
    CHECK(v.textures == 1 && v.mip == 2 && v.capacity == 64);
    CHECK_EQ(v.resident, v.wanted + 1);
    auto initial = capture("overview");
    const auto text = Scene::saveToText(engine, GENESIS_ASSET_DIR);
    CHECK(text.find("estuary.gvt") != std::string::npos);
    click(engine, "atlas_pause");
    CHECK_EQ(s.vt_budget, 0u);
    click(engine, "atlas_next");
    step();
    CHECK_EQ(v.mip, 0u);
    CHECK(v.pending > 0 && !v.uploaded);
    auto fallback = capture("fallback");
    CHECK(fallback.meanAbsDifference(initial) > .05f);
    click(engine, "atlas_pause");
    settle();
    auto detail = capture("detail");
    CHECK(detail.meanAbsDifference(fallback) > .01f);
    click(engine, "atlas_grid");
    CHECK(s.vt_borders);
    auto grid = capture("grid");
    CHECK(grid.meanAbsDifference(detail) > .002f);
    click(engine, "atlas_grid");
    click(engine, "atlas_rate");
    CHECK_EQ(s.vt_budget, 4u);
    for (int i = 0; i < 4; ++i)
    {
        click(engine, "atlas_next");
        settle();
    }
    CHECK(v.evicted > 0 && v.resident == 64);
    auto other = capture("other");
    CHECK(other.meanAbsDifference(detail) > .05f);
    click(engine, "atlas_prev");
    click(engine, "atlas_home");
    settle();
    CHECK(capture("return").meanAbsDifference(initial) < .0005f);
    auto &library = rs.scene();
    auto mat = library.findMaterial("Estuary");
    CHECK(mat && mat->virtualBaseColor());
    if (!mat)
        return;
    const auto base = Render::TextureSlot::BaseColor;
    auto source = mat->textureSource(base);
    auto copy = library.cloneMaterial(*mat, "Shared atlas");
    CHECK(copy->virtualBaseColor() == mat->virtualBaseColor());
    CHECK(!copy->setTexture(Render::TextureSlot::Emissive, source));
    copy->clearTexture(base);
    CHECK(!copy->virtualBaseColor());
    mat->setTextureEnabled(base, false);
    step();
    CHECK_EQ(v.textures, 0u);
    mat->setTextureEnabled(base, true);
    settle();
    CHECK_EQ(v.textures, 1u);
    click(engine, "atlas_next");
    auto old = mat->slots[(size_t)base].texture.pages;
    CHECK(library.reloadImportedTexture(source) > 0);
    CHECK(mat->virtualBaseColor() && mat->virtualBaseColor() != old.get());
    settle();
    CHECK(v.resident == v.wanted + 1 && v.evicted == 0);
    CHECK(engine.collectScriptErrors().empty());
    click(engine, "atlas_next");
    engine.world().clear();
    CHECK(Scene::loadFromText(engine, text, GENESIS_ASSET_DIR).ok);
    CHECK_EQ(s.vt_budget, 2u);
    settle();
    CHECK_EQ(v.textures, 1u);
    engine.world().clear();
    CHECK(Scene::loadFromText(engine, R"({"entities":[]})", GENESIS_ASSET_DIR).ok);
    step();
    CHECK(s.vt_budget == 4 && !s.vt_borders && !v.textures);
    engine.world().clear();
    CHECK(Scene::loadFromText(engine, R"({
        "materials":[{"name":"Small","textures":{"base_color":"textures/estuary.gvt"}}],
        "entities":[{"name":"Camera","transform":{"position":[0,0,6]},
            "components":{"camera":{"primary":true,"fov":54}}},
            {"name":"Tile","mesh":{"kind":"plane","size":1,"detail":1},"material":"Small",
             "transform":{"euler":[90,0,0]}}]})",
                              GENESIS_ASSET_DIR)
              .ok);
    settle();
    CHECK_EQ(v.mip, 5u);
    CHECK_EQ(v.wanted, 1u);
    CHECK(!engine.device()->deviceLost());
}
