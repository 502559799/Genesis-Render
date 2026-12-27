#pragma once

#include "renderer/render_ubo.hpp"
#include "external/json.hpp"

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace Genesis::Render
{
    struct MaterialOp
    {
        const char *name;
        const char *label;
        int opcode;
        int inputs;
        const char *help;
    };
    const std::vector<MaterialOp> &materialOps();
    const MaterialOp *materialOp(const std::string &name);

    struct MaterialNode
    {
        int id = 0;
        std::string op;
        Math::Vec2 position{0.f, 0.f};
        std::array<int, 3> inputs{};
        std::array<float, 3> value{1.f, 1.f, 1.f};
        std::string expression;
    };

    struct MaterialGraph
    {
        static constexpr int max_nodes = 32;
        static constexpr int max_expression = 256;
        static constexpr const char *channels[] = {"base_color", "emissive", "roughness", "metallic"};
        bool enabled = true;
        std::vector<MaterialNode> nodes;
        std::array<int, 4> outputs{}; // zero keeps the existing surface input
        Math::Vec2 output_position{480.f, 8.f};

        void remove(int id);
        nlohmann::json serialize() const;
    };

    // Immutable once installed. The same program may be shared by clones,
    // edited by replacement, and restored on undo without touching mesh data.
    struct MaterialProgram
    {
        MaterialGraph graph;
        MaterialGraphCode code{};
        int count = 0;
    };
    using MaterialProgramPtr = std::shared_ptr<const MaterialProgram>;

    MaterialProgramPtr compileMaterialGraph(const MaterialGraph &graph, std::string &error);
    MaterialProgramPtr loadMaterialGraph(const nlohmann::json &doc, std::string &error);
}
