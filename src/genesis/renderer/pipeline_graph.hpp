/*
 * Genesis Render - Data-driven Visual Pipeline Graph (DAG)
 *
 * Represents a user-editable node pipeline (nodes, typed input/output pins,
 * links, inline parameters, solo preview, presets, JSON serialization).
 * Compiles via cycle checking, backward reachability dead-node culling and
 * Kahn topological ordering, then drives `FrameGraph::FrameGraph` + RHI passes
 * identically across OpenGL, Vulkan, Metal and WebGPU.
 */
#ifndef __GENESIS_RENDER_PIPELINE_GRAPH_HPP__
#define __GENESIS_RENDER_PIPELINE_GRAPH_HPP__

#include "foundation_layer/math/math.hpp"
#include "renderer/render_ubo.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace Genesis
{
    namespace Render
    {
        enum class GraphNodeKind : uint32_t
        {
            DirectionalShadow = 0,
            ScenePass,
            SSAO,
            Bloom,
            HdrComposite,
            GaussianBlur,
            SobelEdge,
            ChromaticAberration,
            ColorGrade,
            StylizedFX,
            TwoWayBlend,
            ViewportOutput,
            PostProcess,
            CameraCommands,
            CustomCommands,
            RayTrace,
            HybridTrace,
            GaussianSplats,
            ScreenText,
            TAA,
            ScreenReflection,
            DepthOfField,
            ColorLut,
            FXAA,
            Count
        };

        enum class GraphPinType : uint32_t
        {
            ShadowMap = 0,
            DepthBuffer,
            HdrColor,
            AmbientOcclusion,
            BloomBuffer,
            ColorImage // Display-referred linear colour stream
        };

        enum class PipelinePreset : uint32_t
        {
            CinematicPbr = 0,
            SplitNeonVsPbr,
            DreamySoftGlow,
            RetroCyberCrt,
            MaterialGlow,
            CameraEffects,
            Count
        };

        struct GraphPinDef
        {
            const char *name = "";
            GraphPinType type = GraphPinType::ColorImage;
            bool optional = false;
        };

        struct GraphNodeSpec
        {
            GraphNodeKind kind = GraphNodeKind::ScenePass;
            const char *type_id = "";
            const char *display_name = "";
            const char *category = "";
            const char *tooltip = "";
            Math::Color header_color = Math::Color(0.25f, 0.45f, 0.75f, 1.0f);
            std::vector<GraphPinDef> inputs;
            std::vector<GraphPinDef> outputs;
        };

        enum SceneLayer : uint32_t
        {
            SceneOpaque = 1u, SceneTransparent = 2u, SceneParticles = 4u,
            SceneWorldText = 8u, SceneDebug = 16u,
            AllSceneLayers = SceneOpaque | SceneTransparent | SceneParticles | SceneWorldText | SceneDebug
        };

        enum HybridGraphMode { HybridDiffuseGI = 1, HybridCompareRaster = 2, HybridRayQueue = 4, HybridShowTiles = 8 };

        struct GraphNode
        {
            uint32_t id = 0;
            GraphNodeKind kind = GraphNodeKind::ScenePass;
            std::string title;
            std::string asset; // GaussianSplats PLY or ColorLut strip
            Math::Vec2 pos = Math::Vec2(100.0f, 100.0f); // Canvas coordinates
            bool enabled = true;
            uint32_t scene_layers = AllSceneLayers;

            // Generic node parameters (interpreted per GraphNodeKind):
            //   params.x, params.y, params.z, params.w + mode + tint
            int mode = 0;
            Math::Vec4 params = Math::Vec4(1.0f, 1.0f, 0.0f, 0.0f);
            Math::Color tint = Math::Color(0.15f, 0.92f, 1.0f, 1.0f);

            ShadingMode sceneShading() const
            {
                return mode == 1 ? ShadingMode::BlinnPhong : mode == 2 ? ShadingMode::Unlit : ShadingMode::CookTorrance;
            }

            bool isCameraFilter() const
            {
                return kind == GraphNodeKind::ScreenReflection || kind == GraphNodeKind::DepthOfField ||
                       kind == GraphNodeKind::ColorLut || kind == GraphNodeKind::FXAA;
            }

            // Per-frame diagnostics only. Never serialized into a scene or preset.
            const char *bypass_reason = nullptr;

            // Populated by compile():
            bool live = false;         // false if culled by reachability or disabled
            int execution_order = -1;  // 0..N-1 topological index
        };

        struct GraphLink
        {
            uint32_t id = 0;
            uint32_t from_node = 0;
            uint32_t from_slot = 0;
            uint32_t to_node = 0;
            uint32_t to_slot = 0;
        };

        class PipelineGraph
        {
        public:
            PipelineGraph();

            void clear();
            void loadPreset(PipelinePreset preset);
            static const char *presetName(PipelinePreset preset);

            // Registry metadata for palette UI & pin type checking
            static const GraphNodeSpec &nodeSpec(GraphNodeKind kind);
            static bool nodeKindFromId(const std::string &type_id, GraphNodeKind &out);
            static bool pinsCompatible(GraphPinType output_type, GraphPinType input_type);

            // Graph editing operations
            uint32_t addNode(GraphNodeKind kind, const Math::Vec2 &canvas_pos);
            bool removeNode(uint32_t node_id);
            GraphNode *findNode(uint32_t node_id);
            const GraphNode *findNode(uint32_t node_id) const;
            int32_t compiledIndex(uint32_t id) const;

            // Connects output pin -> input pin. Rejects incompatible pin types,
            // self-loops and DAG cycles; replaces any existing link on the target
            // input slot automatically.
            bool addLink(uint32_t from_node, uint32_t from_slot,
                         uint32_t to_node, uint32_t to_slot,
                         std::string *reason_out = nullptr);
            bool removeLink(uint32_t link_id);
            bool disconnectInput(uint32_t to_node, uint32_t to_slot);

            const GraphLink *findInputLink(uint32_t to_node, uint32_t to_slot) const;

            // Follows input zero through disabled camera filters without
            // changing the editable wires or scheduling their other inputs.
            const GraphLink *executionInput(uint32_t node, uint32_t slot) const;

            // Solo debug preview: 0 = normal ViewportOutput, >0 = preview that node's first output
            void setSoloNode(uint32_t node_id) { solo_node_id_ = node_id; dirty_ = true; }
            uint32_t soloNode() const { return solo_node_id_; }

            void markDirty() { dirty_ = true; }
            bool isDirty() const { return dirty_; }

            // Validates DAG, performs backward reachability culling from the
            // active output (Solo node or ViewportOutput), and produces a
            // deterministic Kahn topological execution order.
            bool compile(std::string *error_out = nullptr);

            const std::vector<GraphNode> &nodes() const { return nodes_; }
            std::vector<GraphNode> &nodes() { return nodes_; }
            const std::vector<GraphLink> &links() const { return links_; }
            const std::vector<uint32_t> &compiledOrder() const { return compiled_order_; }
            uint32_t liveNodeCount() const { return (uint32_t)compiled_order_.size(); }
            uint32_t culledNodeCount() const;
            uint32_t lastPeakTransientTargets() const { return last_peak_transient_targets_; }
            void setLastPeakTransientTargets(uint32_t count) { last_peak_transient_targets_ = count; }
            const std::string &name() const { return name_; }
            void setName(const std::string &n) { name_ = n; }

            // JSON asset persistence (`.graph.json`)
            std::string saveToJson(int indent = 2) const;
            bool loadFromJson(const std::string &json_text, std::string *error_out = nullptr, bool draft = false);
            bool saveToFile(const std::string &path, std::string *error_out = nullptr) const;
            bool loadFromFile(const std::string &path, std::string *error_out = nullptr);

        private:
            bool wouldCreateCycle(uint32_t from_node, uint32_t to_node) const;
            static void applyDefaultNodeParams(GraphNode &node);

            std::string name_ = "Cinematic PBR Pipeline";
            uint32_t next_node_id_ = 1;
            uint32_t next_link_id_ = 1;
            uint32_t solo_node_id_ = 0;
            uint32_t last_peak_transient_targets_ = 0;
            bool dirty_ = true;
            std::vector<GraphNode> nodes_;
            std::vector<GraphLink> links_;
            std::vector<uint32_t> compiled_order_;
            std::vector<int32_t> compiled_index_;
            // Dense input table of link indices, safe when an undo snapshot copies the graph.
            std::vector<size_t> input_offsets_, input_links_;
        };
    } // namespace Render
} // namespace Genesis

#endif /* __GENESIS_RENDER_PIPELINE_GRAPH_HPP__ */
