#include "test_gpu_utils.hpp"
#include "game/ui_layout.hpp"
#include "scene/scene_loader.hpp"
#include "resource/procedural_mesh.hpp"
#include <filesystem>
#include <cstring>

using namespace Genesis;
using namespace gpu_test;

TEST(p23_solstice, budget_relight_refit_and_clear)
{
    Render::IrradianceVolume grid;
    auto box = std::make_shared<MeshData>(Procedural::makeBox());
    const auto slab = Math::Mat4::scale(Math::Vec3(40,.2f,40));
    Render::GpuLight sun{};
    sun.direction_cone = {0,-1,0,0};
    sun.color_intensity = {1,1,1,4};
    float shift = 0;
    auto step = [&](uint64_t revision, uint32_t budget) {
        Render::AtmosphereStats stats;
        grid.begin(revision,{0,2.5f,0},2.f);
        grid.add(box,Math::Mat4::translate({shift,0,0})*slab,{.8f,.2f,.05f},{0.f,0.f,0.f});
        grid.update(&sun,1,budget,stats);
        return stats;
    };
    auto first = step(1,12);
    CHECK_EQ(first.probes,12u);
    CHECK_EQ(first.rays,12u*64u);
    CHECK_EQ(first.builds,1u);
    CHECK(first.hits>0 && first.shadow_rays>0);
    const auto &down = grid.data()[4];
    CHECK(down.x>down.y && down.y>down.z && down.z>0);
    CHECK(grid.data()[1].x < down.x);
    for (int i=0;i<8;++i) CHECK_EQ(step(1,12).builds,0u);
    CHECK_EQ(step(1,12).rays,0u);
    CHECK_EQ(step(1,12).probes,108u);
    sun.color_intensity.w=0;
    auto dark=step(1,500);
    CHECK_EQ(dark.updated,36u);
    CHECK_EQ(dark.builds,0u);
    CHECK_NEAR(grid.data()[4].x,0.f,1e-6f);
    shift=1.f;
    auto moved=step(1,4);
    CHECK_EQ(moved.updated,4u);
    CHECK_EQ(moved.builds,0u);
    auto reset=step(2,3);
    CHECK_EQ(reset.probes,3u);
    CHECK_EQ(reset.builds,1u);
    grid.begin(2,{0,2.5f,0},2.f);
    Render::AtmosphereStats empty;
    grid.update(nullptr,0,4,empty);
    CHECK_EQ(empty.instances,0u);
    CHECK_EQ(empty.probes,0u);
    CHECK_EQ(grid.data()[6].w,0.f);
    // A ceiling above the probes blocks the sun without intersecting the
    // downward probe rays. Direct illumination of the floor must vanish.
    sun.color_intensity.w=4;
    grid.begin(2,{0,2.5f,0},2.f);
    grid.add(box,slab,{1,1,1},{0,0,0});
    grid.add(box,Math::Mat4::translate({0,5,0})*slab,{1,1,1},{0,0,0});
    Render::AtmosphereStats blocked;
    grid.update(&sun,1,1,blocked);
    CHECK(blocked.shadow_rays>0 && blocked.instances==2 && blocked.builds==1);
    CHECK_NEAR(grid.data()[4].x,0.f,1e-6f);
}

namespace
{
    void saveCapture(const Image &image, const std::string &mode)
    {
        if (const char *dir = std::getenv("GENESIS_P23_CAPTURE_DIR"))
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
        if (!l) return;
        float x = l->clip_rect.x + l->clip_rect.z * 0.5f, y = l->clip_rect.y + l->clip_rect.w * 0.5f;
        engine.input().injectMouseMove(x, y);
        engine.input().injectMouseButton(0, true, x, y);
        CHECK(engine.tick());
        engine.input().injectMouseButton(0, false, x, y);
        CHECK(engine.tick());
    }
}



TEST_GPU(p23_solstice, resolve_lighting_controls_and_reload)
{
    TestEngine te;
    if (!te.init(960,540,false,true)) return;
    auto &engine=te.engine;
    auto &rs=engine.render();
    auto &s=rs.settings();
    auto scene=Scene::loadFromFile(engine,assetPath("scenes/p23_solstice.scene.json"),GENESIS_ASSET_DIR);
    CHECK_MSG(scene.ok,scene.error.c_str());
    if (!scene.ok) return;
    auto run=[&](int n){ for(int i=0;i<n;++i) CHECK(engine.tick()); };
    run(8);
    const auto &a=rs.stats().atmosphere;
    CHECK(a.active && a.probes==108 && a.instances>0);
    CHECK_EQ(a.rays,0u);
    CHECK_EQ(a.builds,0u);
    const auto text=Scene::saveToText(engine,GENESIS_ASSET_DIR);
    click(engine,"sol_wind");
    CHECK_EQ(s.cloud_speed,0.f);
    auto capture=[&](const char *name){
        Image image;
        CHECK(te.capture(image));
        CHECK(image.averageLuminance()>.04f && image.averageLuminance()<.96f);
        saveCapture(image,name);
        // Exclude the HUD from every image difference.
        if (image.valid()) std::fill_n(image.rgba.begin(),image.width*120*4,0);
        return image;
    };
    click(engine,"sol_sky");
    auto sky=capture("sky");
    CHECK_EQ(a.updated,0u);
    run(3);
    auto still=capture("still");
    CHECK(still.meanAbsDifference(sky)<.0001f);
    click(engine,"sol_cloud");
    auto clear=capture("clear");
    CHECK(sky.meanAbsDifference(clear)>.01f);
    click(engine,"sol_cloud");
    click(engine,"sol_sky");
    auto on=capture("lit");
    click(engine,"sol_gi");
    CHECK(!s.ddgi && !a.probes && !a.rays);
    auto noGI=capture("no_gi");
    click(engine,"sol_fog");
    CHECK(!s.volume_fog);
    auto clouds=capture("clouds");
    click(engine,"sol_cloud");
    CHECK(!s.volume_clouds && !a.active);
    auto off=capture("off");
    std::printf("  GI %.6f fog %.6f clouds %.6f\n",on.meanAbsDifference(noGI),
                noGI.meanAbsDifference(clouds),clouds.meanAbsDifference(off));
    CHECK(on.meanAbsDifference(noGI)>.002f);
    CHECK(noGI.meanAbsDifference(clouds)>.002f);
    CHECK(clouds.meanAbsDifference(off)>.001f);
    click(engine,"sol_gi");
    run(7);
    auto left=capture("left");
    CHECK(a.probes==108 && !a.updated);
    click(engine,"sol_move");
    CHECK(a.updated>0 && a.rays>0 && a.hits>0 && a.builds==0);
    run(7);
    auto right=capture("right");
    CHECK(right.meanAbsDifference(left)>.004f);
    // Compare the same geometry with the emitter on the right, GI on vs off.
    click(engine,"sol_gi");
    auto rightDark=capture("right_dark");
    CHECK(right.meanAbsDifference(rightDark)>.002f);
    click(engine,"sol_gi");
    run(7);
    CHECK_EQ(a.rays,0u);
    click(engine,"sol_cloud");
    click(engine,"sol_fog");
    click(engine,"sol_wind");
    CHECK(s.cloud_speed>0.f);
    s.taa_enabled=true;
    rs.inspectPasses(true);
    run(3);
    bool preview=false;
    for(const auto &pass:rs.passPreviews())
        if(pass.pass=="Atmosphere + DDGI" && pass.thumbnail) preview=true;
    CHECK(preview && rs.stats().taa_active);
    rs.inspectPasses(false);
    s.render_scale=.75f;
    run(2);
    CHECK(rs.stats().scene_width==720 && a.active);
    s.render_scale=1.f;
    s.framegraph=false;
    run(2);
    CHECK(a.active);
    s.use_pipeline_graph=true;
    rs.pipelineGraph().loadPreset(Render::PipelinePreset::CinematicPbr);
    run(3);
    CHECK(a.active && rs.stats().pipeline_fallback.empty());
    CHECK(engine.collectScriptErrors().empty());
    engine.world().clear();
    CHECK(Scene::loadFromText(engine,text,GENESIS_ASSET_DIR).ok);
    CHECK(s.ddgi && s.volume_fog && s.volume_clouds && s.probe_budget==18);
    run(1);
    CHECK_EQ(a.probes,18u);
    engine.world().clear();
    CHECK(Scene::loadFromText(engine,R"({"entities":[]})",GENESIS_ASSET_DIR).ok);
    run(1);
    CHECK(!s.ddgi && !s.volume_fog && !s.volume_clouds && !a.active && !a.probes);
    CHECK(!engine.device()->deviceLost());
}