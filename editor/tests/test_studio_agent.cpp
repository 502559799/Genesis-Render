// Offline unless --live-model is explicitly requested. The worker, MCP, CLI,
// Lua runtime, GPU, screenshot capture and standalone package replay are real.
#include "editor/core/game_studio.hpp"
#include "editor/core/studio_agent.hpp"
#include "editor/core/studio_process.hpp"
#include "external/json.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
using Genesis::Editor::Studio::AgentTask;
using namespace Genesis::Editor;
using Op = AgentTask::Op;
using Json = nlohmann::json;

static_assert(Studio::workerTimeout == std::chrono::minutes(8));
static_assert(Studio::approvedAssetTimeout == std::chrono::minutes(150));

static void check(bool ok, const std::string &message)
{
    if (!ok) throw std::runtime_error(message);
}

static std::string read(const fs::path &file)
{
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

#if defined(__APPLE__) || defined(__linux__)
// Protocol tests launch this executable in place of Python. Even a broken
// approval check cannot start a real asset job or query a local provider.
static constexpr char quote[] = "Concept: 1 credit\nHumanoid + rig: 4 credits\nTotal: 5 credits";
static constexpr char retryQuote[] = "Concept: already done\nRetry humanoid only: 4 credits";
static constexpr char zeroQuote[] = "No paid assets left\nTotal: 0 credits";
static constexpr char assetProgress[] = "Background / elapsed 25s / 80% / task fixture-123";
static constexpr char providerStatus[] = "Images: offline fixture\n3D: offline fixture";

static Json fixtureResponse(const Json &req)
{
    for (const auto *key : {"GENESIS_LLM_API_KEY", "GENESIS_IMAGE_API_KEY", "GENESIS_3D_API_KEY", "OPENAI_API_KEY"})
        check(!std::getenv(key), "worker inherited provider settings");
    check(req.dump().find("fixture-secret") == std::string::npos, "worker received credentials");
    const std::string op = req.at("op");
    const bool resume = req.at("resume").get<bool>(), approved = req.at("approve_assets").get<bool>();
    const bool local = req.at("local_background").get<bool>();
    const bool models = req.at("external_3d").get<bool>(), rig = req.at("auto_rig").get<bool>();
    if (op != "generate")
    {
        check(!models && !rig && !resume && !approved && !local && req.at("image_provider") == "procedural" &&
              req.at("visual_review") == false && req.at("assembly_review") == false, "billable options outside generation");
        if (op == "providers")
        {
            check(!req.contains("root") && !req.contains("prompt") && !req.contains("work"), "query leaked a draft");
            return {{"kind", "ready"}, {"providers", providerStatus}};
        }
        check(op == "verify" || op == "apply" || op == "undo" || op == "redo", "unknown operation");
        return {{"kind", "ready"}, {"summary", op}};
    }

    const std::string prompt = req.at("prompt");
    check(local == (resume && !approved && (prompt == "local background" || prompt == "skip requote")),
          "unexpected local background flag");
    if (prompt == "model pause")
    {
        check(!models && !rig && !approved, "rig without 3D or approval on model resume");
        if (resume) return {{"kind", "ready"}, {"summary", "resumed"}};
        return {{"kind", "error"}, {"text", "interrupted"}, {"resumable", true},
                {"can_local_background", true}, {"check_original", true}};
    }
    if (prompt == "skip requote" || prompt == "early model")
    {
        if (!resume) return {{"kind", "error"}, {"text", "paused"}, {"resumable", true}, {"asset_retry", true},
                             {"can_local_background", prompt == "skip requote"}, {"check_original", prompt == "early model"}};
        if (prompt == "early model")
            std::cout << R"({"kind":"model","system":"unexpected","user":"before approval"})" << std::endl;
        return {{"kind", "ready"}, {"summary", "skipped approval"}};
    }
    if (prompt == "empty quote") return {{"kind", "ready"}, {"approval", " \n "}};
    if (prompt == "extra reply")
    {
        std::cout << Json{{"kind", "ready"}, {"approval", quote}}.dump() << std::endl;
        return {{"kind", "ready"}};
    }
    const bool background = prompt == "local background" || prompt == "check original";
    check(models && rig && req.at("image_provider") == "external" && req.at("visual_review") == true &&
          (prompt == "budget" || background) && req.at("template") == "3d_physics_arcade", "lost draft options");
    const auto checkpoint = fs::path(req.at("work").get<std::string>()) / "fixture-step";
    const auto step = read(checkpoint);
    check(resume == !step.empty() && approved == (step == "quoted" || step == "requoted"), "unexpected approval");
    if (step.empty())
    {
        std::cout << R"({"kind":"model","system":"design","user":"budget"})" << std::endl;
        std::string line;
        std::getline(std::cin, line);
        check(Json::parse(line).at("text") == "plan", "missing design step");
        std::ofstream(checkpoint) << "quoted";
        return {{"kind", "ready"}, {"approval", quote}};
    }
    if (step == "quoted")
    {
        std::ofstream(checkpoint) << "failed";
        if (background)
            return {{"kind", "error"}, {"resumable", true}, {"asset_retry", true}, {"text", "background pending"},
                    {"can_local_background", true}, {"check_original", true}};
        return {{"kind", "error"}, {"resumable", true}, {"asset_retry", true}, {"text", "humanoid failed"}};
    }
    if (step == "failed")
    {
        std::ofstream(checkpoint) << "requoted";
        if (background)
        {
            std::cout << Json{{"kind", "progress"}, {"text", assetProgress}}.dump() << std::endl;
            return {{"kind", "ready"}, {"approval", zeroQuote}};
        }
        return {{"kind", "ready"}, {"approval", retryQuote}};
    }
    check(step == "requoted", "bad fixture step");
    return {{"kind", "ready"}, {"summary", "verified"}, {"files", Json::array({"models/hero.glb"})}};
}

static void testProtocol(const fs::path &executable, const fs::path &home)
{
    const auto *python = std::getenv("GENESIS_STUDIO_PYTHON");
    const std::string original = python ? python : "";
    check(!setenv("HOME", home.c_str(), 1) && !unsetenv("GENESIS_PROVIDERS_CONFIG") &&
          !setenv("GENESIS_STUDIO_PYTHON", executable.c_str(), 1) &&
          !setenv("GENESIS_LLM_BASE_URL", "http://127.0.0.1:1/v1", 1) &&
          !setenv("GENESIS_LLM_MODEL", "test/model-1", 1) &&
          !unsetenv("GENESIS_LLM_API_KEY") && !unsetenv("OPENAI_API_KEY") &&
          !setenv("GENESIS_IMAGE_API_KEY", "fixture-secret", 1) &&
          !setenv("GENESIS_3D_API_KEY", "fixture-secret", 1), "could not isolate fixture");
    AgentTask query("", false, "", true, true, true, true, true, true);
    auto result = query.run(Op::Providers, "private text");
    check(result.error.empty() && result.providers == providerStatus && result.preview.empty() &&
          result.model.find("test/model-1") != std::string::npos, "status query without project or LLM: " + result.error);
    check(!setenv("GENESIS_LLM_API_KEY", "fixture-secret", 1) &&
          !setenv("GENESIS_LLM_MODEL", "https://fixture-secret.invalid", 1), "could not set fixture model");
    const auto root = (home / "fixture").string();
    AgentTask task(root, true, "gl", true, true, true, true);
    int calls = 0;
    auto model = [&](const std::string &, const std::string &) { ++calls; return "plan"; };
    auto run = [&](Op op) { return task.run(op, "budget", "3d_physics_arcade", false, model); };
    check(!run(Op::Approve).error.empty(), "accepted approval before design");
    check(!run(Op::LocalBackground).error.empty(), "accepted local background before design");
    result = run(Op::Generate);
    check(result.error.empty() && result.approval == quote && result.preview.empty() &&
          !result.resumable && calls == 1, "expected quote after design: " + result.error);
    check(!run(Op::Apply).error.empty(), "applied unverified quote");
    result = run(Op::Providers);
    check(result.providers == providerStatus && result.model == "custom", "unredacted provider status");
    result = run(Op::Approve);
    check(result.error == "humanoid failed" && result.asset_retry && result.resumable &&
          !result.can_local_background && !result.check_original &&
          result.approval.empty() && result.preview.empty(), "missing retryable asset failure");
    check(!run(Op::Approve).error.empty(), "approval reused after partial failure");
    check(!run(Op::LocalBackground).error.empty(), "legacy retry enabled local background");
    result = run(Op::Resume);
    check(result.error.empty() && result.approval == retryQuote && result.preview.empty(), "retry skipped quote");
    result = run(Op::Approve);
    check(result.error.empty() && result.summary == "verified" && result.approval.empty() &&
          !result.preview.empty() && calls == 1, "approved retry did not reach draft review");
    check(!run(Op::Approve).error.empty() && run(Op::Apply).summary == "apply", "wrong action after verification");

    for (const auto choice : {Op::LocalBackground, Op::Resume})
    {
        AgentTask recovery(root, true, "gl", true, true, true, true);
        const char *prompt = choice == Op::LocalBackground ? "local background" : "check original";
        auto step = [&](Op op) { return recovery.run(op, prompt, "3d_physics_arcade", false, model); };
        check(step(Op::Generate).approval == quote && !step(Op::LocalBackground).error.empty(),
              "local background allowed on an approval page");
        result = step(Op::Approve);
        check(result.asset_retry && result.can_local_background && result.check_original &&
              !step(Op::Approve).error.empty(), "missing background recovery choices or reused approval");
        const int before = calls;
        result = step(choice);
        const auto progress = recovery.progress();
        check(result.error.empty() && result.approval == zeroQuote && result.preview.empty() &&
              !result.resumable && !result.can_local_background && !result.check_original &&
              !progress.empty() && progress.back() == assetProgress && calls == before, "expected zero-cost quote");
        check(!step(Op::LocalBackground).error.empty() && !step(Op::Resume).error.empty() &&
              !step(Op::Apply).error.empty(), "reused retry choice or bypassed zero-cost approval");
        check(step(Op::Approve).summary == "verified", "zero-cost approval did not continue");
    }
    for (const auto choice : {Op::LocalBackground, Op::Resume})
    {
        AgentTask malformed(root, true, "gl", true);
        const bool use_local = choice == Op::LocalBackground;
        const char *prompt = use_local ? "skip requote" : "early model";
        auto step = [&](Op op) { return malformed.run(op, prompt, "", false, model); };
        result = step(Op::Generate);
        check(result.asset_retry && result.can_local_background == use_local && result.check_original == !use_local,
              "independent recovery flags not preserved");
        const int before = calls;
        result = step(choice);
        check(!result.error.empty() && result.preview.empty() && calls == before &&
              !step(Op::LocalBackground).error.empty() && !step(Op::Resume).error.empty() &&
              !step(Op::Approve).error.empty(), "invalid response bypassed reapproval or retained retry");
    }

    AgentTask local(root, false, "gl", true, true, true, true);
    check(local.run(Op::Verify).summary == "verify" && local.run(Op::Undo).summary == "undo", "non-generation flags");
    AgentTask paused(root, true, "gl", false, false, false, true);
    result = paused.run(Op::Generate, "model pause", "", false, model);
    check(result.resumable && !result.asset_retry && !result.can_local_background && !result.check_original &&
          !paused.run(Op::LocalBackground, "model pause", "", false, model).error.empty() &&
          paused.run(Op::Resume, "model pause", "", false, model).summary == "resumed", "wrong model resume");
    for (const char *prompt : {"empty quote", "extra reply"})
    {
        AgentTask malformed(root, true, "gl", true);
        result = malformed.run(Op::Generate, prompt, "", false, model);
        check(!result.error.empty() && result.approval.empty() && result.preview.empty() &&
              !malformed.run(Op::Approve, prompt, "", false, model).error.empty(), "accepted invalid quote");
    }
    AgentTask cancelled(root, true, "gl", true, true, true, true);
    check(cancelled.run(Op::Generate, "budget", "3d_physics_arcade", false, model).approval == quote, "no quote");
    cancelled.cancel();
    result = cancelled.run(Op::Approve, "budget", "3d_physics_arcade", false, model);
    check(!result.error.empty() && !result.resumable && result.approval.empty() && !fs::exists(root), "cancel failed");
    check(original.empty() ? !unsetenv("GENESIS_STUDIO_PYTHON") : !setenv("GENESIS_STUDIO_PYTHON", original.c_str(), 1),
          "cannot restore interpreter");
    std::printf("[agent] PASS: offline providers, quote, approval, retry, cancellation and local-only operations\n");
}
#endif

int main(int argc, char **argv)
{
#if defined(__APPLE__) || defined(__linux__)
    if (argc == 4 && std::string(argv[1]) == "-B" && std::string(argv[2]) == "-u")
    {
        try
        {
            std::string line;
            std::getline(std::cin, line);
            std::cout << fixtureResponse(Json::parse(line)).dump() << std::endl;
            return 0;
        }
        catch (const std::exception &) { return 2; }
    }
#endif
    const auto dir = fs::temp_directory_path() /
        ("genesis_agent_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(dir)) return 2;
    const auto root = dir / "星轨 Stage 1";
#if defined(__APPLE__)
    const std::string backend = "metal";
#else
    const std::string backend = "gl";
#endif
    try
    {
#if defined(__APPLE__) || defined(__linux__)
        if (argc == 1 || (argc == 2 && std::string(argv[1]) == "--test-agent-protocol"))
        {
            testProtocol(fs::canonical(argv[0]), dir);
            if (argc == 2)
            {
                fs::remove_all(dir);
                return 0;
            }
        }
        // Opt-in, billable provider check. Use only a fresh template, never a
        // user's saved project. Fail on transport errors or unchanged gameplay.
        if (argc == 2 && std::string(argv[1]) == "--live-model")
        {
            AgentTask task(root.string(), true, backend);
            auto result = task.run(Op::Generate,
                "Create a minimal 2d_top_down survival game using the existing template. "
                "Keep its visuals and controls. Award exactly 17 points per full second survived instead of 10. "
                "Make one small edit in scripts/main.lua, no new assets. For the playtest press space for 2 frames, "
                "press d for 12 frames then wait 60 frames. Keep the design under 100 words.", "2d_top_down");
            for (const auto &line : task.progress())
                if (line.find(" model: ") != std::string::npos)
                    std::printf("[live] %s\n", line.c_str());
            check(result.error.empty(), result.error);
            check(!fs::exists(root), "live draft published without approval");
            check(Json::parse(result.test).at("after").at("score") == 17, "expected 17 points after one second");
            check(fs::file_size(result.preview) > 100, "missing playtest preview");
            std::printf("[live] PASS: model, gameplay, 17 points, preview and package replay\n");
            fs::remove_all(dir);
            return 0;
        }

        // The Python fixture binds an ephemeral loopback port. Never use the user's provider.
        if ((argc == 3 || argc == 4) && std::string(argv[1]) == "--test-local-http")
        {
            const std::string port = argv[2];
            check(!port.empty() && port.find_first_not_of("0123456789") == std::string::npos, "bad fixture port");
            const std::string url = "http://127.0.0.1:" + port + "/v1";
            check(!setenv("GENESIS_LLM_BASE_URL", url.c_str(), 1) &&
                  !setenv("GENESIS_LLM_MODEL", "studio-test", 1) &&
                  !setenv("GENESIS_LLM_API_KEY", "local-fixture-only", 1), "cannot set loopback config");
            const std::string mode = argc == 4 ? argv[3] : "";
            const bool vision = mode == "vision" || mode == "vision-chat";
            AgentTask task(root.string(), true, backend, false, vision);
            const bool hud = mode == "resume-hud";
            const auto prompt = hud ? "3D 跳跃奖励 17 分并更新 HUD" : "每秒奖励 17 分";
            const auto base = hud ? "3d_physics_arcade" : "2d_top_down";
            auto job = std::async(std::launch::async, [&] {
                return task.run(Op::Generate, prompt, base);
            });
            if (mode == "cancel" || mode == "stream")
            {
                using namespace std::chrono_literals;
                bool observed = false;
                while (job.wait_for(25ms) != std::future_status::ready)
                {
                    const auto lines = task.progress();
                    if (lines.empty()) continue;
                    const auto &status = lines.back();
                    if (mode == "stream" && status.find("Reported model: studio-returned") != std::string::npos &&
                        status.find("first text ") != std::string::npos && status.find("/  2 chars") != std::string::npos &&
                        status.find("last text") != std::string::npos)
                    {
                        observed = true;
                        break;
                    }
                    if (mode == "cancel" && status.find("Requested model: studio-test") != std::string::npos &&
                        status.find("elapsed 1s") != std::string::npos)
                    {
                        observed = true;
                        task.cancel();
                        check(job.wait_for(3s) == std::future_status::ready, "HTTP transfer did not stop");
                        break;
                    }
                }
                check(observed, "missing live progress while model transfer was pending");
            }
            auto result = job.get();
            if (mode == "resume" || hud)
            {
                check(!fs::exists(root) && result.resumable &&
                      result.error.find(hud ? "2/2: HUD" : "Gameplay generation: Model stream ended") != std::string::npos,
                      "expected a resumable draft: " + result.error);
                result = task.run(Op::Resume, prompt, base);
            }
            if (!mode.empty() && mode != "stream" && mode != "resume" && mode != "chat-stream" && !hud && !vision)
            {
                check(!result.error.empty(), "model failure was reported as success");
                std::printf("%s\n", result.error.c_str());
            }
            else
            {
                check(result.error.empty(), result.error);
                check(Json::parse(result.test).at("after").at("score") == 17, "requested gameplay did not change");
                check(result.quality.find(vision ? "91/100" : "Not assessed") != std::string::npos,
                      "wrong visual result: " + result.quality);
                if (vision) check(result.quality.find("86/100") != std::string::npos, "missing brief score");
                if (hud) check(result.diff.find("Jump bonus:") != std::string::npos, "missing HUD edit");
            }
            check(!fs::exists(root), "draft published without approval");
            fs::remove_all(dir);
            return 0;
        }
#endif
        check(argc == 1, "unsupported test arguments or platform");
        {
            // Exercise the same design gate as the panel with a real Player and no network.
            const auto game = dir / "Widget game";
            AgentTask ui(game.string(), true, backend, false, false, false, false, true, false,
                         AgentTask::UI::Components);
            auto widgetModel = [](const std::string &, const std::string &user) -> std::string {
                const auto task = Json::parse(user);
                check(task.at("ui_policy") == "components" &&
                      task.at("scene_schema").at("components").contains("ui_widget"), "missing UI contract");
                if (!task.contains("api"))
                    return R"({"archetype":"2d_arcade","design":"Press Add","assets":[],
                        "scene_ui":{"widgets":{"add":"button"},"probe":"add","prefabs":["prefabs/add.prefab.json"]},
                        "brief":{"goal":"Score","loop":"Click","controls":"Add","outcome":"Points",
                        "visuals":"Counter","assumptions":[],"requirements":[{"source":1,
                        "acceptance":"Score increases","check":{"field":"score","op":"increase"}}]}})";
                check(!task.contains("diagnostic"), task.value("diagnostic", "unexpected repair"));
                Json prefab = Json::parse(R"({"prefab_version":1,"entities":[{"name":"Add","components":{
                    "ui_layout":{"offset":[80,80],"size":[200,80]},
                    "ui_widget":{"kind":"button","id":"add","text":"Add"}}}]})");
                Json response = Json::parse(R"({"summary":"Click counter","edits":[
                    {"path":"scenes/main.scene.json","append_entities":[{"name":"Counter",
                     "prefab":{"source":"prefabs/add.prefab.json"}}]}],
                    "actions":[{"type":"click_button","id":"add"}]})");
                response["edits"].push_back({{"path","prefabs/add.prefab.json"},{"content",prefab.dump()}});
                response["edits"].push_back({{"path","scripts/main.lua"},{"content",R"lua(
local score=0
function start() end
function tick(dt)
    if genesis.ui_clicked("add") then score=score+1 genesis.ui_text("add","Add "..score) end
end
__GENESIS_PLAYTEST__={snapshot=function() return {score=score} end,
    reset=function() score=0 end,setSeed=function() end}
)lua"}});
                return response.dump();
            };
            auto result = ui.run(Op::Plan, "Click Add", "2d_arcade", false, widgetModel);
            check(result.design_review.find("add (button)") != std::string::npos, "UI plan: " + result.error);
            result = ui.run(Op::AcceptDesign, "Click Add", "2d_arcade", false, widgetModel);
            check(result.error.empty() && result.quality.find("package: add") != std::string::npos,
                  "widget verification: " + result.error);
            check(!fs::exists(game) && ui.run(Op::Apply).error.empty(), "widget draft publication failed");
            AgentTask verifyUI(game.string(), false, backend);
            result = verifyUI.run(Op::Verify);
            check(result.error.empty() && Json::parse(result.test).at("after").at("score") == 1,
                  "offline prefab replay: " + result.error);
        }
        int calls = 0;
        auto model = [&](const std::string &system, const std::string &user) -> std::string {
            const auto task = Json::parse(user);
            if (task.contains("subjects"))
            {
                check(calls == 3 && task.at("subjects").size() == 1 && task.at("subjects").contains("scene"),
                      "expected only the scene for an audio-only asset plan");
                return R"({"visual":88,"brief_match":90,"unverified":["Audio"],
                    "subjects":{"scene":{"first":"ok","second":"ok","evidence":"HUD clear in both frames"}}})";
            }
            check(system.find("Genesis Game Studio Skill") != std::string::npos, "missing game skill");
            ++calls;
            if (!task.contains("api"))
            {
                check(task.at("request_parts").at(0).at("text") == "向右移动获得额外分数", "missing source text");
                return R"({"design":"Move right to collect a bonus. Dodge the waves.","archetype":"2d_top_down",
                    "brief":{"goal":"收集奖励","loop":"向右移动","controls":"按 D","outcome":"加分",
                    "visuals":"星空","assumptions":["奖励 42 分"],"requirements":[
                    {"source":1,"acceptance":"向右获得 42 分","check":{"field":"score","op":"becomes","value":42}},
                    {"source":1,"acceptance":"分数可见","check":null}]},
                    "assets":[{"path":"audio/bonus.wav","kind":"sfx","preset":"coin"}]})";
            }
            check(task.at("brief").at("goal") == "收集奖励", "lost approved requirements");
            check(task.at("api").at("globals").contains("game_ui"), "missing reflected schema");
            check(task.at("files").contains("scripts/main.lua"), "missing sources");
            const auto active = calls == 2 ? "physics:unknownMethod()" :
                "if x > w * .5 then score = score + require('lib.bonus') end";
            if (calls == 3) check(task.contains("diagnostic"), "no repair feedback");
            const std::string score = "score = math.floor(elapsed) * cfg.points";
            Json edits = Json::array();
            edits.push_back({{"path", "scripts/main.lua"},
                             {"old", calls == 2 ? score : std::string("physics:unknownMethod()")},
                             {"new", calls == 2 ? score +
                                "\n    if score == 0 and x > w * .5 then audio:playFile('audio/bonus.wav', -8) end\n    " + active
                                : std::string(active)}});
            edits.push_back({{"path", "scripts/lib/bonus.lua"}, {"content", "return 42\n"}});
            return Json{{"summary", "向右移动获得额外分数"}, {"edits", edits},
                        {"actions", Json::array({{{"type","press"},{"key","space"},{"frames",2}},
                                                {{"type","press"},{"key","d"},{"frames",8}}})}}.dump();
        };
        AgentTask job(root.string(), true, backend, false, true, false, false, true, true);
        auto draft = job.run(Op::Plan, "向右移动获得额外分数", "2d_top_down", false, model);
        check(draft.error.empty() && draft.design_review.find("score becomes 42") != std::string::npos &&
              draft.preview.empty() && calls == 1 && !fs::exists(root), "expected design gate: " + draft.error);
        for (auto op : {Op::Resume, Op::Approve, Op::Apply})
            check(!job.run(op).error.empty(), "skipped design approval");
        draft = job.run(Op::AcceptDesign, "向右移动获得额外分数", "2d_top_down", false, model);
        for (const auto &msg : job.progress()) std::printf("[agent] %s\n", msg.c_str());
        check(draft.error.empty(), "generation: " + draft.error);
        check(draft.quality.find("HUD clear in both frames") != std::string::npos,
              "missing two-frame review: " + draft.quality);
        check(fs::file_size(draft.comparison) > 100 && draft.before.empty(), "missing assembly comparison");
        const auto results = Json::parse(draft.test);
        check(results.at("snapshot_checks") == Json::array({"R1"}) && results.at("manual_checks") == Json::array({"R2"})
              && !draft.criteria.empty(), "incorrect design verification");
        check(draft.assembly.find("audio/bonus.wav") != std::string::npos &&
              results.at("assembly").at(0).at("package_match") == true, "missing audio assembly evidence");
        check(fs::file_size(draft.preview) > 100, "no real playtest preview during review");
        check(!fs::exists(root) && calls == 3 && draft.diff.find("lib.bonus") != std::string::npos,
              "unexpected write, missing diff or wrong repair count");
        auto saved = job.run(Op::Apply);
        check(saved.error.empty(), "save: " + saved.error);
        check(fs::file_size(root / ".studio/preview.png") > 100 && fs::file_size(root / "audio/bonus.wav") > 100 &&
              fs::file_size(root / "packages/studio-verified.gpkg") > 100, "missing cover, generated audio or package");
        Studio::Project opened;
        check(Studio::read((root / "scenes/main.scene.json").string(), opened), "not a tunable project");
        const auto main = root / "scripts/main.lua";
        const auto initial = read(main);
        auto iterate = [](const std::string &, const std::string &content) -> std::string {
            const auto task = Json::parse(content);
            check(task.at("recent").size() == 1, "lost conversation");
            if (!task.contains("api")) return R"({"design":"Extend the existing bonus."})";
            return R"({"summary":"Double bonus","edits":[{"path":"scripts/lib/bonus.lua","old":"42","new":"84"}]})";
        };
        AgentTask second(root.string(), false, backend);
        draft = second.run(Op::Generate, "再翻倍", "", false, iterate);
        check(draft.error.empty(), "iteration: " + draft.error);
        const auto bonus = root / "scripts/lib/bonus.lua";
        check(read(bonus) == "return 42\n", "wrote before approval");
        std::ofstream(main, std::ios::app) << "-- changed externally\n";
        check(!second.run(Op::Apply).error.empty(), "stale draft was accepted");
        std::ofstream(main, std::ios::binary) << initial;
        saved = second.run(Op::Apply);
        check(saved.error.empty() && read(bonus) == "return 84\n", "update: " + saved.error);
        check(Studio::conversation(root.string()).turns.size() == 2, "missing second turn");
        AgentTask undo(root.string(), false, backend);
        const auto backup = root / ".studio" /
            Json::parse(read(root / ".studio/undo.json")).at("undo").back().at(0).get<std::string>();
        check(fs::is_regular_file(backup / "index.json"), "missing restore point");
        saved = undo.run(Op::Undo);
        check(saved.error.empty() && read(bonus) == "return 42\n" && initial == read(main), "undo: " + saved.error);
        check(!fs::exists(backup), "stale restore point after undo");
        check(Studio::conversation(root.string()).turns.size() == 1, "history was not restored");
        check(Studio::conversation(root.string()).redo_count == 1, "missing redo after undo");
        check(undo.run(Op::Redo).error.empty() && read(bonus) == "return 84\n", "redo failed");
        check(undo.run(Op::Undo).error.empty() && read(bonus) == "return 42\n", "undo after redo failed");
        AgentTask local(root.string(), false, backend);
        draft = local.run(Op::Verify);
        check(draft.error.empty() && fs::file_size(draft.preview) > 100, "verify: " + draft.error);
        check(Json::parse(draft.test).at("snapshot_checks") == Json::array({"R1"}), "lost offline checks after undo");
        check(draft.assembly.find("audio/bonus.wav") != std::string::npos, "lost asset checks after undo");

        // The new A test passes immediately, but the first attempt breaks the D test.
        int revisions = 0;
        auto extend = [&](const std::string &, const std::string &content) -> std::string {
            auto task = Json::parse(content);
            check(task.at("preserve_checks").at(0).at("checks").at(0) == "score becomes 42", "lost prior contract");
            if (!task.contains("api"))
                return R"({"design":"Add a left bonus.","brief":{"goal":"Collect","loop":"Move","controls":"A",
                    "outcome":"Bonus","visuals":"Stars","assumptions":[],"requirements":[{"source":1,
                    "acceptance":"Left awards 7","check":{"field":"score","op":"becomes","value":7}}]}})";
            if (++revisions == 1)
                return R"json({"summary":"Add left bonus","edits":[{"path":"scripts/main.lua",
                    "old":"score = score + require('lib.bonus') end",
                    "new":"score = score + require('lib.bonus') + 1 elseif x < w * .5 then score = score + 7 end"}],
                    "actions":[{"type":"press","key":"space","frames":2},{"type":"press","key":"a","frames":8}]})json";
            check(task.at("diagnostic").get<std::string>().find("Previous turn -1: R1 failed") != std::string::npos,
                  "missing previous turn failure: " + task.at("diagnostic").dump());
            return R"json({"summary":"Retain right bonus","edits":[{"path":"scripts/main.lua",
                "old":"require('lib.bonus') + 1","new":"require('lib.bonus')"}]})json";
        };
        AgentTask branch(root.string(), false, backend);
        draft = branch.run(Op::Plan, "向左移动加七分", "", false, extend);
        check(draft.design_review.find("Keep previous checks") != std::string::npos, "missing checks: " + draft.error);
        draft = branch.run(Op::AcceptDesign, "向左移动加七分", "", false, extend);
        check(draft.error.empty() && revisions == 2, "earlier behavior was not repaired: " + draft.error);
        const auto updated = Json::parse(draft.test);
        check(updated.at("after").at("score") == 7 && updated.at("previous").at(0).at("after").at("score") == 42,
              "new and previous checks did not run independently");
        check(branch.run(Op::Apply).error.empty() && Studio::conversation(root.string()).redo_count == 0,
              "new branch kept abandoned redo");
        AgentTask replay(root.string(), false, backend);
        draft = replay.run(Op::Verify);
        check(draft.error.empty() && Json::parse(draft.test).at("previous").at(0).at("assembly").size() == 1,
              "offline replay lost the previous asset contract: " + draft.error);
        std::printf("[agent] PASS: generation, repair, package, conflict, undo/redo, cross-turn repair, offline replay\n");
    }
    catch (const std::exception &e)
    {
        std::fprintf(stderr, "[agent] FAIL: %s\n", e.what());
        fs::remove_all(dir);
        return 1;
    }
    fs::remove_all(dir);
    return 0;
}
