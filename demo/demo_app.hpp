/*
 * Genesis Render - interactive demo application.
 *
 * Every engine capability has an entry point here:
 *
 *   Scenes          C++ showcase / scene built purely by Lua through RTTI /
 *                   CommandBuffer + custom pipeline Lua demo / empty
 *   Material Editor material library, live preview (render texture drawn by a
 *                   command buffer), reflected parameters, texture slots
 *                   (files or render textures), assign to entities
 *   Inspector       entity hierarchy + every component edited through RTTI
 *   CommandBuffer   render-to-texture security camera, post effects, the
 *   Lab             programmable (custom) pipeline, statistics
 *   SDF Text Lab    2D screen text and 3D world text (billboard / oriented)
 *   Lua Console     runs snippets against the reflected engine API
 */
#ifndef __GENESIS_DEMO_APP_HPP__
#define __GENESIS_DEMO_APP_HPP__

#include "ai/ai_scene_generator.hpp"
#include "api/encoder_decoder_api.hpp"
#include "api/ray_tracing_api.hpp"
#include "media/media_player.hpp"
#include "model_viewer.hpp"
#include "flappy_bird.hpp"
#include "gomoku.hpp"
#include "vision_fx_studio.hpp"
#include "audio_fx_studio.hpp"
#include "filesystem_import_studio.hpp"
#include "engine/engine.hpp"
#include "reflection/engine_bindings.hpp"
#include "renderer/command_buffer.hpp"
#include "renderer/gaussian_splat.hpp"
#include "renderer/hybrid_pipeline.hpp"
#include "renderer/pipeline_graph.hpp"
#include "renderer/render_texture.hpp"
#include "script/js_system.hpp"

#include <memory>
#include <string>
#include <vector>

namespace Demo
{
    using namespace Genesis;

#ifndef GENESIS_ASSET_DIR
#define GENESIS_ASSET_DIR "assets"
#endif

    enum class SceneKind
    {
        Showcase = 0,      // C++ built scene (models, materials, labels)
        LuaScene = 1,      // assets/scripts/scene_builder.lua (pure RTTI)
        LuaCommandBuffer,  // showcase + assets/scripts/commandbuffer_demo.lua
        Physics,           // rigid bodies, colliders, hinge, debug shapes
        Game,              // physics mini-game loaded from an asset package
        Gaussian,          // 3D gaussian splat viewer
        Package,           // generic .gpkg scene loaded at runtime
        Animation,         // 2D sprite + 3D compute vertex animation
        RayTracing,        // GPU compute ray tracer page
        HybridRT,          // shared mesh GBuffer + BVH ray query + denoise
        Media,             // libav* video + audio playback
        ResultGlb,         // single GLB target + four PBR reference spheres
        FrameGraph,        // Filament-style FrameGraph dynamic pipeline + PBR material models
        WebGPUShowcase,    // dedicated backend-parity validation scene (GLB + all material models)
        Empty,
        Animation3D,       // keyframes, tree/state machine, skinning and ragdoll
        Particles,         // deterministic world-space 3D particle playground
        FlappyBird,        // deterministic 2D CommandBuffer mini-game
        Gomoku,            // human-vs-AI board game
        Vision,            // macOS camera + MediaPipe 7-model vision + gesture/expression particles
        Audio,             // Godot-style AudioServer + MP3/DSP/2D/3D spatial + audio-reactive particles
        AssetPipelineLab,  // Godot-style runtime Asset Pipeline + FileSystem & Import verification stage
        AiSceneStudio,     // AI Native chat-to-scene studio (LLM + pluggable external 3D providers)
        GraphStudio,       // Visual drag-and-drop node graph pipeline editor
        VideoSprite,       // Video + sequence-frame component showcase
        Count
    };
    const char *sceneName(SceneKind k);
    bool sceneFromName(const std::string &name, SceneKind &out);

    struct DemoOptions
    {
        RHI::BackendType backend = RHI::BackendType::OpenGL;
        bool headless = false;
        bool validation = false;
        bool enable_ui = true;
        bool enable_script = true;
        uint32_t frames = 0;
        uint32_t width = 1280;
        uint32_t height = 720;
        std::string screenshot;
        std::string showcase_dir;
        std::string asset_dir = GENESIS_ASSET_DIR;
        SceneKind scene = SceneKind::ResultGlb;
        Render::HybridRenderSettings hybrid_settings;
        float hybrid_center_x = 0.0f;
        std::string script; // extra script file attached as a script entity (.lua / .js)
        std::string package; // .gpkg loaded by --scene package / game
        std::string model;   // initial GLB/glTF for the PBR viewer
        std::string splat;
        Render::GaussianComputeMode gaussian_compute = Render::GaussianComputeMode::Auto;
        std::string lab;    // pre-enabled lab: material | commandbuffer | custom | text | physics | gaussian | package | ai | graph
        std::string ai_prompt;    // optional startup prompt for AiSceneStudio
        std::string graph_preset; // optional startup preset or .graph.json path for GraphStudio
        bool selftest = false;
        bool tour = false;        // scripted feature walkthrough (camera, material edits, pipelines, scenes)
        std::string record_dir;   // save every frame as DIR/frame_NNNN.png (fixed time step)
        float record_fps = 15.0f;
        float fixed_delta_time = 0.0f;
        VisionLaunchOptions vision_options;
        AudioLaunchOptions audio_options;
        bool reimport_all_on_start = false;
        std::string import_asset_on_start;
    };

    class DemoApp
    {
    public:
        Engine engine;
        DemoOptions options;

        ~DemoApp() { ai_generator_.waitIdle(); }

        bool initialize();
        void shutdown();
        void tick(float dt); // after Engine::tick: logic + command buffer recording
        void handleShortcuts();
        // Drives every scene, panel and interaction path for a few frames each
        // (used by --selftest); returns the number of errors logged meanwhile.
        int selfTest();
        // Length of the --tour timeline in seconds.
        static constexpr float kTourSeconds = 16.0f;

        std::string asset(const std::string &relative) const;

    private:
        // ---- scenes -------------------------------------------------------
        void applyPendingScene();
        void loadScene(SceneKind kind);
        void resetWorld();
        void buildShowcase(bool with_monitor = true);
        void buildMinimalRig(); // camera + sun + environment
        void buildPhysicsScene();
        void buildGaussianScene();
        void buildGameScene();
        void buildFlappyBirdScene();
        void updateFlappyBird(float dt);
        void buildGomokuScene();
        void updateGomoku(float dt);
        void buildVisionScene();
        void updateVisionScene(float dt);
        void buildAudioScene();
        void updateAudioScene(float dt);
        void buildAssetPipelineScene();
        void buildAnimationScene();
        void buildAnimation3DScene();
        void buildParticleScene();
        void updateFeatureScenes(float dt);
        void buildRayTracingScene();
        void buildHybridRTScene();
        void buildMediaScene();
        void buildResultGlbScene();
        void buildFrameGraphScene();
        void buildWebGPUShowcaseScene();
        void buildAiStudioScene();
        void buildGraphStudioScene();
        void updateAiStudio(float dt);
        void updateGraphStudio(float dt);
        bool submitAiScenePrompt(const std::string &prompt, bool force_sync = false);
        bool loadGeneratedSceneAsset(const std::string &path, const std::string *json_override = nullptr);
        void refreshAiSavedScenes();
        void applyGraphPreset(int preset_index);
        void refreshModelList();
        void applyPendingModel();
        bool loadPackage(const std::string &path, std::string *error = nullptr);
        void buildFromActivePackage();
        void recordPhysicsDebug();
        void recordGaussian();
        void recordRayTracing();
        void recordHybridRT();
        void updateMedia(float dt);
        void refreshPackageList();
        ECS::Entity attachScript(const std::string &path, const std::string &entity_name);
        ECS::Entity spawnFile(const std::string &path, const std::string &name, const Math::Vec3 &pos, float scale);
        ECS::Entity spawnMesh(const std::string &name, const Reflect::MeshAssetPtr &mesh, const Render::MaterialPtr &mat,
                              const Math::Vec3 &pos, float scale = 1.0f);
        ECS::Entity addLabel(ECS::Entity e, const std::string &text, float height, const Math::Color &color);
        void registerLabBuffers();

        // ---- per frame ----------------------------------------------------
        void animate(float dt);
        void tourStep(float dt);
        void recordMaterialPreview();
        void recordMonitor();
        void recordCustomPipeline();
        void recordTextLab();

        // ---- UI -------------------------------------------------------------
        void drawUI(Engine &e);
        void drawMenuBar();
        void drawEnginePanel();
        void drawRenderPanel();
        void drawInspectorPanel();
        void drawMaterialPanel();
        void drawModelPanel();
        void drawCommandBufferPanel();
        void drawTextPanel();
        void drawPhysicsPanel();
        void drawGaussianPanel();
        void drawPackagePanel();
        void drawGamePanel();
        void drawAnimationPanel();
        void drawAnimation3DPanel();
        void drawParticlePanel();
        void animationAction(const std::string &action);
        bool editAnimationKeyTime(int track_index, int key_index, float new_time);
        void particleAction(const std::string &action);
        void drawHybridEditor();
        void drawRayTracingPanel();
        void drawCodecPanel();
        void drawApisPanel();
        void drawFrameGraphPanel();
        void drawAiStudioPanel();
        void drawGraphStudioPanel();
        void drawProfilerPanel();
        void drawMediaPanel();
        void drawConsolePanel();
        void drawLogPanel();
        void drawHelpPanel();
        void drawTextureSlot(const Render::MaterialPtr &mat, Render::TextureSlot slot);
        void runConsole(const std::string &code);
        Render::MaterialPtr selectedMaterial();
        Render::MaterialPtr entityMaterial(ECS::Entity e);

        // ---- state ----------------------------------------------------------
        SceneKind scene_ = SceneKind::ResultGlb;
        SceneKind pending_scene_ = SceneKind::Count; // Count = nothing pending
        float time_ = 0.0f;
        float tour_time_ = 0.0f;
        int tour_phase_ = -1;

        ECS::Entity camera_;
        ECS::Entity sun_;
        ECS::Entity warm_;
        ECS::Entity cool_;
        ECS::Entity selected_;
        bool animate_lights_ = true;
        float sun_elevation_ = 45.0f;
        float sun_azimuth_ = 35.0f;

        // windows
        bool show_engine_ = true;
        bool show_render_ = false;
        bool show_inspector_ = false;
        bool show_material_ = false;
        bool show_model_ = false;
        bool show_cb_ = false;
        bool show_text_ = false;
        bool show_physics_ = false;
        bool show_gaussian_ = false;
        bool show_package_ = false;
        bool show_game_ = false;
        bool show_animation_ = false;
        bool show_animation3d_ = false;
        bool show_particles_ = false;
        bool show_raytracing_ = false;
        bool show_hybrid_editor_ = false;
        bool show_codec_ = false;
        bool show_apis_ = false;
        bool show_framegraph_ = false;
        bool show_ai_studio_ = false;
        bool show_graph_studio_ = false;
        bool show_profiler_ = false;
        bool show_media_ = false;
        bool show_vision_ = false;
        bool show_audio_ = false;
        bool show_filesystem_ = false;
        int capture_frames_left_ = 0;
        std::string capture_dir_ = "capture";
        bool show_console_ = false;
        bool show_log_ = false;
        bool show_help_ = false;

        ModelViewer model_viewer_;
        std::vector<std::string> model_files_;
        std::string pending_model_;
        std::string model_status_;
        char model_path_[4096] = "";
        char model_directory_[4096] = "";
        bool model_uniform_scale_ = true;
        bool model_auto_frame_ = true;
        Math::Vec3 model_euler_ = Math::Vec3(0.0f);
        Math::Quat model_ui_rotation_ = Math::Quat::identity();

        // Material editor
        int material_index_ = -1;
        bool scroll_to_material_ = true;
        char material_filter_[64] = "";
        int preview_mesh_ = 0; // sphere | box | torus | helmet
        bool preview_rotate_ = true;
        bool preview_sky_ = true;
        float preview_yaw_ = 0.0f;
        Render::RenderTexturePtr preview_hdr_;
        Render::RenderTexturePtr preview_ldr_;
        Render::CommandBufferPtr preview_cb_;
        std::vector<Reflect::MeshAssetPtr> preview_meshes_;
        std::vector<std::string> texture_files_;

        // CommandBuffer lab
        bool monitor_enabled_ = true;
        Render::RenderTexturePtr monitor_rt_;
        Render::CommandBufferPtr monitor_cb_;
        Render::MaterialPtr monitor_mat_;
        ECS::Entity monitor_screen_;
        bool custom_pipeline_ = false;
        bool applied_custom_ = false; // last value written to RenderSettings::pipeline_mode
        int custom_effect_a_ = (int)Render::PostEffect::Edge;
        int custom_effect_b_ = (int)Render::PostEffect::None;
        bool custom_pip_ = true;
        bool custom_split_ = false;
        Render::RenderTexturePtr custom_scene_;
        Render::RenderTexturePtr custom_ldr_;
        Render::RenderTexturePtr custom_fx_;
        Render::CommandBufferPtr custom_cb_;
        Render::CommandBufferPtr hud_cb_;

        // SDF text lab
        bool text2d_enabled_ = true;
        char text2d_[256] = "Genesis SDF text - 2D";
        float text2d_size_ = 42.0f;
        float text2d_pos_[2] = {360.0f, 440.0f};
        Math::Color text2d_color_ = Math::Color(1.0f, 0.85f, 0.3f, 1.0f);
        float text2d_outline_ = 0.2f;
        Math::Color text2d_outline_color_ = Math::Color(0.0f, 0.0f, 0.0f, 1.0f);
        int text2d_align_ = 0;
        bool text3d_enabled_ = true;
        char text3d_[256] = "SDF text in 3D";
        float text3d_size_ = 0.45f;
        bool text3d_billboard_ = false;
        bool text3d_spin_ = true;
        bool text3d_depth_ = true;
        float text3d_outline_ = 0.15f;
        Math::Vec3 text3d_pos_ = Math::Vec3(0.0f, 3.2f, 0.0f);
        Math::Color text3d_color_ = Math::Color(0.3f, 0.9f, 1.0f, 1.0f);

        // Physics lab
        bool physics_debug_ = true;
        bool physics_paused_ = false;
        int physics_spawn_kind_ = 0; // 0 sphere, 1 box, 2 capsule
        float physics_spawn_height_ = 6.0f;
        float physics_spawn_spread_ = 0.5f;
        uint64_t physics_last_steps_ = 0;

        // Gaussian splat lab
        Gaussian::GaussianSplatCloud gaussian_cloud_;
        Gaussian::SplatSettings gaussian_settings_ = Gaussian::SplatSettings::gsplatExact();
        std::string gaussian_load_error_;
        std::string gaussian_path_;
        char gaussian_path_input_[512] = "";
        bool gaussian_auto_orbit_ = true;

        // Packages / mini-game
        std::vector<std::string> package_files_;
        int package_index_ = 0;
        std::string package_manifest_;
        std::string package_status_;
        bool package_scene_loaded_ = false;
        std::string game_status_;
        FlappyBirdGame flappy_;
        Render::CommandBufferPtr flappy_cb_;
        GomokuGame gomoku_;
        Render::CommandBufferPtr gomoku_cb_;
        VisionFXStudio vision_studio_;
        AudioFXStudio audio_studio_;
        FileSystemImportStudio filesystem_studio_;

        // Animation lab
        ECS::Entity anim_sprite_ = ECS::nullEntity();
        ECS::Entity anim_vertex_ = ECS::nullEntity();
        bool sprite_playing_ = true;
        float sprite_fps_ = 16.0f;
        float vertex_amplitude_ = 0.22f;
        float vertex_frequency_ = 2.2f;
        float vertex_speed_ = 2.0f;
        bool vertex_animation_enabled_ = true;

        // Keyframe / skeletal animation and particle editors.
        ECS::Entity anim3d_character_ = ECS::nullEntity();
        ECS::Entity anim3d_second_ = ECS::nullEntity();
        ECS::Entity particle_fountain_ = ECS::nullEntity();
        ECS::Entity particle_burst_ = ECS::nullEntity();
        ECS::Entity particle_local_ = ECS::nullEntity();
        ECS::Entity particle_world_ = ECS::nullEntity();
        int animation_clip_index_ = 0;
        int animation_track_index_ = 0;
        int animation_key_index_ = 0;
        int particle_selected_ = 0;
        float animation_crossfade_seconds_ = 0.25f;
        float animation_additive_weight_ = 0.25f;
        bool animation_use_tree_ = true;
        char animation_io_path_[512] = "assets/animations/editor_clip.anim.json";
        char particle_io_path_[512] = "assets/particles/editor_emitter.json";
        std::string animation_editor_status_;
        std::string particle_editor_status_;

        // Ray tracing lab
        Render::CommandBufferPtr rt_cb_;
        API::RTSettings rt_settings_;
        std::vector<API::RTSphere> rt_scene_;
        bool rt_auto_trace_ = true;
        bool rt_trace_requested_ = true;
        std::string rt_status_;
        double rt_last_ms_ = 0.0;
        Render::HybridSceneMesh hybrid_showcase_;
        float hybrid_center_x_ = 0.0f;
        bool hybrid_move_pending_ = false;
        std::unique_ptr<Render::HybridPipeline> hybrid_pipeline_;
        Render::HybridRenderSettings hybrid_settings_;
        uint32_t hybrid_pending_width_ = 0;
        uint32_t hybrid_pending_height_ = 0;

        // Media player lab
        std::unique_ptr<Media::MediaPlayer> media_player_;
        Render::CommandBufferPtr media_cb_;
        RHI::RHITexture *media_texture_ = nullptr;
        RHI::RHISampler *media_sampler_ = nullptr;
        uint64_t media_serial_ = 0;
        int media_texture_width_ = 0;
        int media_texture_height_ = 0;
        float media_volume_ = 0.8f;
        char media_path_[512] = "";
        std::string media_status_;
        bool no_audio_device_ = false;

        // Codec lab
        std::string codec_status_;
        bool codec_busy_ = false;
        bool codec_capture_requested_ = false;

        // Console language: 0 Lua, 1 JavaScript
        int console_language_ = 0;
        char console_[2048] = "";
        std::vector<std::string> console_history_;

        // AI Native Scene Studio (LLM + pluggable external 3D providers)
        struct AiChatEntry
        {
            std::string role;
            std::string text;
            std::string asset_path;
            std::string badge;
            double latency_ms = 0.0;
        };
        AI::AiSceneGenerator ai_generator_;
        std::vector<AiChatEntry> ai_chat_history_;
        bool ai_scroll_to_bottom_ = false;
        char ai_prompt_buf_[2048] =
            "赛博朋克霓虹超跑展厅，中央停放 Bugatti 跑车，两侧悬浮发光能量环与黄金铬金材质球，空中飘散火花与魔法粒子";
        char ai_base_url_buf_[256] = "";
        char ai_model_buf_[128] = "gpt-4.1";
        int ai_mode_index_ = 0; // 0 Auto (Remote LLM + fallback), 1 Remote Strict, 2 Local Semantic Synthesizer
        bool ai_refine_current_ = false;
        bool ai_use_external_3d_ = false;
        int ai_ext3d_max_credits_ = 100;
        int ai_ext3d_quota_ = -1;
        std::string ai_ext3d_status_;
        bool ai_show_json_preview_ = false;
        bool ai_initialized_config_ = false;
        std::vector<std::string> ai_discovered_models_;
        std::vector<std::string> ai_saved_scenes_;
        std::string ai_active_scene_path_;
        std::string ai_active_scene_json_;
        std::string ai_status_;
        char ai_export_path_[512] = "";

        // Visual Drag-and-Drop Pipeline Graph Studio
        int graph_preset_index_ = 1; // default: SplitNeonVsPbr
        uint32_t graph_selected_node_ = 0;
        float graph_pan_x_ = 26.0f;
        float graph_pan_y_ = 34.0f;
        bool graph_dragging_link_ = false;
        uint32_t graph_drag_node_ = 0;
        uint32_t graph_drag_pin_ = 0;
        bool graph_drag_is_output_ = true;
        bool graph_show_thumbnails_ = true;
        bool graph_animate_scene_ = true;
        char graph_io_path_[512] = "";
        std::string graph_editor_status_;
        ECS::Entity graph_hero_ = ECS::nullEntity();
        ECS::Entity graph_ring_ = ECS::nullEntity();
    };

} // namespace Demo

#endif /* __GENESIS_DEMO_APP_HPP__ */
