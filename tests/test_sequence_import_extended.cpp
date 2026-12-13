#include "test_framework.hpp"
#include "assets/asset_pipeline.hpp"

#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

using namespace Genesis;
using namespace Genesis::Assets;

namespace
{
    namespace fs = std::filesystem;
    using Json = nlohmann::json;

    struct SequenceFiles
    {
        fs::path root = fs::temp_directory_path() /
                        ("genesis_sequence_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));

        SequenceFiles() { fs::create_directories(root); }
        ~SequenceFiles()
        {
            std::error_code ec;
            fs::remove_all(root, ec);
        }

        void manifest(const std::string &name, const Json &doc) const
        {
            const auto text = doc.dump();
            fs::create_directories((root / name).parent_path());
            CHECK(ResourceIO::writeFile((root / name).string(), text.data(), text.size()));
        }

        void image(const std::string &name, uint32_t w, uint32_t h, uint8_t red) const
        {
            std::vector<uint8_t> rgba;
            for (uint32_t y = 0; y < h; ++y)
                for (uint32_t x = 0; x < w; ++x)
                    rgba.insert(rgba.end(), {red, uint8_t(x), uint8_t(y), 255});
            fs::create_directories((root / name).parent_path());
            CHECK(ResourceIO::writeImagePNG((root / name).string(), w, h, rgba.data()));
        }
    };

    Json descriptor(const AssetPipeline &pipe, const std::string &name)
    {
        const auto *rec = pipe.findAsset(name);
        CHECK(rec && rec->state == ImportState::UpToDate && rec->import_type == ImportResourceType::SpriteSequence);
        if (!rec) return {};
        std::string text;
        CHECK(ResourceIO::readFileTextDirect(rec->secondary_artifact, text));
        auto doc = Json::parse(text);
        CHECK(fs::path(rec->secondary_artifact).parent_path() / doc.at("atlas").get<std::string>() ==
              fs::path(rec->artifact_path));
        CHECK(doc.at("frame_count") == doc.at("frame_rects").size());
        return doc;
    }
}

TEST(sequence_import, demo_preserves_fixed_rate_and_padding)
{
    SequenceFiles files;
    const auto demo = fs::path(GENESIS_ASSET_DIR) / "textures/sequence_demo";
    CHECK(fs::copy_file(demo / "demo.sprite.json", files.root / "demo.sprite.json"));
    for (int i = 1; i <= 6; ++i)
    {
        const auto frame = "frame_000" + std::to_string(i) + ".png";
        CHECK(fs::copy_file(demo / frame, files.root / frame));
    }
    AssetPipeline pipe;
    const auto source = "res://demo.sprite.json";
    CHECK(pipe.initialize(files.root.string(), false));
    CHECK(pipe.reimport(source));
    const auto doc = descriptor(pipe, source);
    CHECK(doc.at("frame_count") == 6 && doc.at("columns") == 3 && doc.at("rows") == 2);
    CHECK(doc.at("fps") == 12 && doc.at("loop") == true && doc.at("padding") == 2);
    CHECK(!doc.contains("durations"));
    auto frame = ResourceIO::loadImageSource((files.root / "frame_0001.png").string(), true);
    CHECK(frame != nullptr);
    if (!frame) return;
    GtexContainer atlas;
    CHECK(pipe.loadGtexContainer(source, atlas));
    CHECK(atlas.width == (frame->width + 4) * 3 && atlas.height == (frame->height + 4) * 2);
    CHECK(doc.at("frame_rects").at(5) ==
          Json::array({2 * (frame->width + 4) + 2, frame->height + 6, frame->width, frame->height}));
}

TEST(sequence_import, loose_frames_seconds_and_fps_fallback)
{
    SequenceFiles files;
    files.image("a.png", 2, 2, 17);
    files.image("b.png", 4, 4, 99);
    files.manifest("walk.sprite.json", Json::parse(R"({
        "frames":[{"path":"a.png","duration":0.125},{"file":"b.png"},"a.png",{"file":"b.png","duration":0.3}],
        "columns":4,"rows":1,"padding":1,"fps":20,"loop":false,"srgb":false
    })"));
    AssetPipeline pipe;
    const auto source = "res://walk.sprite.json";
    CHECK(pipe.initialize(files.root.string(), false));
    CHECK(pipe.setImportParams(source, builtInDefaultParams(ImportResourceType::SpriteSequence)));
    const auto doc = descriptor(pipe, source);
    CHECK(doc.at("durations") == Json::array({0.125, 0.05, 0.05, 0.3}));
    CHECK(doc.at("loop") == false && doc.at("fps") == 20);
    CHECK(doc.at("frame_rects").at(3) == Json::array({19, 1, 4, 4}));
    const auto *rec = pipe.findAsset(source);
    CHECK(rec && rec->dependencies.size() == 2 && rec->metadata.at("durations") == doc.at("durations"));
    GtexContainer atlas;
    CHECK(pipe.loadGtexContainer(source, atlas));
    CHECK(atlas.width == 24 && atlas.height == 6 && atlas.color_space == 0);
    if (atlas.rgba8_slices.size() == 24 * 6 * 4)
    {
        // The smaller image is centered on the common canvas. The next cell extrudes its own edge.
        CHECK(atlas.rgba8_slices[(24 + 1) * 4 + 3] == 0);
        CHECK(atlas.rgba8_slices[(2 * 24 + 2) * 4] == 17);
        CHECK(atlas.rgba8_slices[6 * 4] == 99 && atlas.rgba8_slices[11 * 4 + 1] == 3);
    }
    CHECK(pipe.setImportParams(source, Json{{"fps", 8}}));
    CHECK(descriptor(pipe, source).at("durations") == Json::array({0.125, 0.125, 0.125, 0.3}));
}

TEST(sequence_import, sheet_partial_grid_and_cached_dependency)
{
    SequenceFiles files;
    files.image("sheet.png", 12, 8, 42);
    files.image("anim/sheet.png", 12, 8, 5);
    files.manifest("anim/grid.seq.json", Json::parse(R"({
        "sheet":"res://sheet.png","columns":3,"rows":2,"frame_count":5,"fps":18,"loop":false,"padding":0
    })"));
    const auto source = "res://anim/grid.seq.json";
    AssetPipeline pipe;
    CHECK(pipe.initialize(files.root.string(), false));
    CHECK(pipe.setDefaultImportParams(ImportResourceType::SpriteSequence,
        Json{{"columns", 1}, {"rows", 1}, {"fps", 25}, {"loop_mode", 1}, {"padding", 1}}, false));
    CHECK(pipe.reimport(source));
    const auto doc = descriptor(pipe, source);
    CHECK(doc.at("frame_count") == 5 && doc.at("columns") == 3 && doc.at("rows") == 2);
    CHECK(doc.at("fps") == 18 && doc.at("loop") == false && !doc.contains("durations"));
    CHECK(doc.at("frame_rects") == Json::parse("[[0,0,4,4],[4,0,4,4],[8,0,4,4],[0,4,4,4],[4,4,4,4]]"));

    CHECK(pipe.initialize(files.root.string(), false));
    const auto *rec = pipe.findAsset(source);
    CHECK(rec && rec->state == ImportState::UpToDate && rec->dependencies.size() == 1);
    if (!rec) return;
    const auto generation = rec->import_generation;
    files.image("sheet.png", 12, 8, 77);
    pipe.pollChanges(true);
    rec = pipe.findAsset(source);
    CHECK(rec && rec->import_generation > generation && rec->state == ImportState::UpToDate);
    GtexContainer atlas;
    CHECK(pipe.loadGtexContainer(source, atlas));
    CHECK(atlas.width == 12 && atlas.height == 8 && !atlas.rgba8_slices.empty() && atlas.rgba8_slices[0] == 77);
    CHECK(fs::remove(files.root / "sheet.png"));
    pipe.pollChanges(true);
    rec = pipe.findAsset(source);
    CHECK(rec && rec->state == ImportState::Failed && !rec->last_error.empty());
    files.image("sheet.png", 12, 8, 83);
    pipe.pollChanges(true);
    rec = pipe.findAsset(source);
    CHECK(rec && rec->state == ImportState::UpToDate);
    CHECK(pipe.loadGtexContainer(source, atlas) && !atlas.rgba8_slices.empty() && atlas.rgba8_slices[0] == 83);
}

TEST(sequence_import, uv_rect_and_portable_descriptor_roundtrip)
{
    SequenceFiles package;
    GtexContainer original;
    Json packed;
    {
        SequenceFiles files;
        files.image("art.png", 16, 8, 127);
        files.manifest("pose.sprite.json", Json::parse(R"({
            "atlas":"art.png","fps":10,"loop":false,"frames":[
                {"uv":[0.25,0.5,1,1],"duration":0.2},
                {"rect":[2,1,3,4]},
                {"uv":[0,0,0.5,0.25],"duration":0.025}
            ]
        })"));
        AssetPipeline pipe;
        CHECK(pipe.initialize(files.root.string(), false));
        const auto source = "res://pose.sprite.json";
        CHECK(pipe.reimport(source));
        const auto doc = descriptor(pipe, source);
        CHECK(doc.at("frame_rects") == Json::parse("[[4,4,12,4],[2,1,3,4],[0,0,8,2]]"));
        CHECK(doc.at("durations") == Json::array({0.2, 0.1, 0.025}));
        CHECK(pipe.loadGtexContainer(source, original));
        auto raw = ResourceIO::loadImageSource((files.root / "art.png").string(), true);
        CHECK(raw && original.rgba8_slices == raw->pixels);

        // Exercise the same runtime projection used by PackageExporter. Only these two files travel.
        packed = spriteSequenceDescriptor(doc, "relocated.gtex");
        CHECK(!packed.contains("source") && !packed.contains("frames") && !packed.contains("params"));
        CHECK(packed.at("durations") == doc.at("durations") && packed.at("frame_rects") == doc.at("frame_rects"));
        package.manifest("media/portable.seq.json", packed);
        CHECK(fs::copy_file(pipe.findAsset(source)->artifact_path, package.root / "media/relocated.gtex"));
    }
    // Neither the source art nor its import cache exists anymore.
    AssetPipeline fresh;
    CHECK(fresh.initialize(package.root.string(), false));
    const auto source = "res://media/portable.seq.json";
    CHECK(fresh.reimport(source));
    CHECK(spriteSequenceDescriptor(descriptor(fresh, source), "relocated.gtex") == packed);
    GtexContainer restored;
    CHECK(fresh.loadGtexContainer(source, restored));
    CHECK(restored.resource_type == ImportResourceType::SpriteSequence);
    CHECK(restored.width == original.width && restored.height == original.height);
    CHECK(restored.rgba8_slices == original.rgba8_slices);
}

TEST(sequence_import, rejects_invalid_geometry_timing_and_missing_images)
{
    SequenceFiles files;
    files.image("a.png", 8, 4, 10);
    AssetPipeline pipe;
    CHECK(pipe.initialize(files.root.string(), false));
    const auto source = "res://invalid.sprite.json";
    for (const auto *bad : {
             R"({"frames":[{"file":"a.png","duration":0}]})",
             R"({"frames":[{"path":"a.png","duration":-1}]})",
             R"({"frames":[{"path":"a.png","duration":"0.1"}]})",
             R"({"atlas":"a.png","durations":[0.1,0.2]})",
             R"({"sheet":"a.png","columns":2,"rows":1,"frame_count":3})",
             R"({"sheet":"a.png","columns":2,"rows":1,"padding":2})",
             R"({"sheet":"a.png","frame_count":4097})",
             R"({"sheet":"a.png","columns":4294967297})",
             R"({"sheet":"a.png","frames":[{"uv":[0,0,1.1,1]}]})",
             R"({"sheet":"a.png","frames":[{"uv":[0.5,0.5,0.5,1]}]})",
             R"({"sheet":"a.png","frames":[{"rect":[5,0,4,4]}]})",
             R"({"sheet":"a.png","frames":[{"rect":[0,1,2]}]})",
             R"({"sheet":"a.png","frames":[{"path":"a.png"}]})",
             R"({"frames":["a.png","missing.png"]})",
             R"({"atlas":"missing.png","columns":2,"rows":1})"})
    {
        files.manifest("invalid.sprite.json", Json::parse(bad));
        std::string error;
        CHECK_MSG(!pipe.reimport(source, &error) && !error.empty(), bad);
    }
    files.image("missing.png", 8, 4, 25);
    pipe.pollChanges(true);
    CHECK(descriptor(pipe, source).at("frame_count") == 2);
}
