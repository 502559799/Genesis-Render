#include "renderer/material_graph.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <unordered_map>

namespace Genesis::Render
{
    using Json = nlohmann::json;

    const std::vector<MaterialOp> &materialOps()
    {
        static const std::vector<MaterialOp> ops = {
            {"color", "Color", GS_OP_COLOR, 0, "Linear RGB color."},
            {"value", "Value", GS_OP_COLOR, 0, "One number on all three channels."},
            {"base", "Base + texture", GS_OP_BASE, 0, "Original base color after sampling the base texture."},
            {"emission", "Emission", GS_OP_EMISSION, 0, "Original emission with strength and texture."},
            {"roughness", "Roughness", GS_OP_ROUGHNESS, 0, "Original roughness including the texture."},
            {"metallic", "Metallic", GS_OP_METALLIC, 0, "Original metallic value including the texture."},
            {"u", "UV / U", GS_OP_U, 0, "Horizontal surface coordinate after UV scale and offset."},
            {"v", "UV / V", GS_OP_V, 0, "Vertical surface coordinate after UV scale and offset."},
            {"time", "Time", GS_OP_TIME, 0, "Render time in seconds."},
            {"rim", "Fresnel rim", GS_OP_RIM, 0, "1 - saturate(dot(normal, view)). Bright at grazing angles."},
            {"normal", "Normal", GS_OP_NORMAL, 0, "World normal after normal mapping."},
            {"position", "Position", GS_OP_POSITION, 0, "World position in scene units."},
            {"add", "Add", GS_OP_ADD, 2, "A + B per channel."},
            {"sub", "Subtract", GS_OP_SUB, 2, "A - B per channel."},
            {"mul", "Multiply", GS_OP_MUL, 2, "A times B. Use to tint or scale a signal."},
            {"div", "Divide", GS_OP_DIV, 2, "A / B. Zero divisor gives zero."},
            {"mix", "Mix", GS_OP_MIX, 3, "Blend A and B using T. 0 selects A, 1 selects B."},
            {"sin", "Sine", GS_OP_SIN, 1, "Sine of A in radians."},
            {"abs", "Absolute", GS_OP_ABS, 1, "Absolute value of A."},
            {"fract", "Fraction", GS_OP_FRACT, 1, "Fractional part of A, for repeating patterns."},
            {"saturate", "Saturate", GS_OP_SATURATE, 1, "Clamp A to [0, 1]."},
            {"dot", "Dot", GS_OP_DOT, 2, "RGB dot product of A and B."},
            {"step", "Step", GS_OP_STEP, 2, "Zero where B < A, one elsewhere."},
            {"red", "Red / X", GS_OP_RED, 1, "Red or X component of A."},
            {"green", "Green / Y", GS_OP_GREEN, 1, "Green or Y component of A."},
            {"blue", "Blue / Z", GS_OP_BLUE, 1, "Blue or Z component of A."},
            {"expression", "Expression", 0, 2, "Write a per-pixel formula with inputs a and b. Apply to validate."}
        };
        return ops;
    }

    const MaterialOp *materialOp(const std::string &name)
    {
        for (const auto &op : materialOps()) if (name == op.name) return &op;
        return nullptr;
    }

    void MaterialGraph::remove(int id)
    {
        nodes.erase(std::remove_if(nodes.begin(), nodes.end(), [id](const auto &n) { return n.id == id; }), nodes.end());
        for (auto &n : nodes) for (int &source : n.inputs) if (source == id) source = 0;
        for (int &source : outputs) if (source == id) source = 0;
    }

    namespace
    {
        // The grammar emits the same instruction words as visual nodes.
        // References are virtual registers, never source strings in a shader.
        using Args = std::array<int, 3>;
        struct Compiler
        {
            std::string error;
            std::vector<GpuVec4> words{GpuVec4{}};
            std::unordered_map<int, const MaterialNode *> nodes;
            std::unordered_map<int, int> registers;
            const char *cursor = nullptr;
            Args arguments{};

            int fail(const std::string &message)
            {
                if (error.empty()) error = message;
                return 0;
            }

            int emit(int op, Args args = {})
            {
                words.emplace_back(float(op), float(args[0]), float(args[1]), float(args[2]));
                return int(words.size()) - 1;
            }

            int literal(float x, float y, float z)
            {
                words.emplace_back(GS_OP_COLOR, x, y, z);
                return int(words.size()) - 1;
            }

            bool take(char c)
            {
                while (std::isspace(static_cast<unsigned char>(*cursor))) ++cursor;
                if (*cursor != c) return false;
                ++cursor;
                return true;
            }

            int atom(int depth)
            {
                if (depth > 24) return fail("Expression nesting exceeds 24.");
                if (take('-')) return emit(GS_OP_SUB, {0, atom(depth + 1)});
                if (take('('))
                {
                    int r = formula(depth + 1);
                    if (!take(')')) return fail("Expected ')'.");
                    return r;
                }
                if (std::isdigit(static_cast<unsigned char>(*cursor)) || *cursor == '.')
                {
                    char *end;
                    float x = std::strtof(cursor, &end);
                    if (end == cursor || !std::isfinite(x) || std::abs(x) > 65504.f) return fail("Invalid number.");
                    cursor = end;
                    return literal(x, x, x);
                }
                const char *start = cursor;
                while (std::isalpha(static_cast<unsigned char>(*cursor))) ++cursor;
                if (start == cursor) return fail("Expected a number, input or function.");
                std::string name(start, cursor);
                if (name == "a" || name == "b") return arguments[name == "a" ? 0 : 1];
                const auto *op = materialOp(name);
                if (!op || !op->opcode || op->opcode == GS_OP_COLOR) return fail("Unknown shader input or function: " + name);
                Args inputs{};
                if (op->inputs)
                {
                    if (!take('(')) return fail("Expected '(' after " + name);
                    for (int i = 0; i < op->inputs; ++i)
                    {
                        if (i && !take(',')) return fail("Missing argument in " + name);
                        inputs[i] = formula(depth + 1);
                    }
                    if (!take(')')) return fail("Expected ')' after " + name);
                }
                return emit(op->opcode, inputs);
            }

            int formula(int depth, int precedence = 0)
            {
                int lhs = atom(depth);
                while (error.empty())
                {
                    int op = take('*') ? GS_OP_MUL : take('/') ? GS_OP_DIV :
                             !precedence && take('+') ? GS_OP_ADD : !precedence && take('-') ? GS_OP_SUB : 0;
                    if (!op) break;
                    int rhs = op == GS_OP_MUL || op == GS_OP_DIV ? atom(depth) : formula(depth, 1);
                    lhs = emit(op, {lhs, rhs});
                }
                return lhs;
            }

            int visit(int id)
            {
                if (!id || !error.empty()) return 0;
                auto found = nodes.find(id);
                if (found == nodes.end()) return fail("Missing node #" + std::to_string(id));
                auto &reg = registers[id];
                if (reg < 0) return fail("Cycle through node #" + std::to_string(id));
                if (reg) return reg;
                reg = -1;
                const auto &n = *found->second;
                const auto *op = materialOp(n.op);
                Args inputs{};
                for (int i = 0; i < 3; ++i)
                {
                    if (i >= op->inputs && n.inputs[i]) return fail("Unexpected input on " + n.op);
                    inputs[i] = visit(n.inputs[i]);
                    if (!error.empty()) return 0;
                }
                if (!op->opcode)
                {
                    arguments = inputs;
                    cursor = n.expression.c_str();
                    reg = formula(0);
                    while (std::isspace(static_cast<unsigned char>(*cursor))) ++cursor;
                    if (*cursor) fail("Unexpected characters in expression.");
                    if (!error.empty()) error = "Node #" + std::to_string(id) + ": " + error;
                    // Disconnected expression inputs read zero. Give an explicit
                    // zero result its own register so it can override the surface.
                    if (!reg) reg = literal(0.f, 0.f, 0.f);
                }
                else if (n.op == "value") reg = literal(n.value[0], n.value[0], n.value[0]);
                else if (n.op == "color") reg = literal(n.value[0], n.value[1], n.value[2]);
                else reg = emit(op->opcode, inputs);
                return reg;
            }

            // Drop dead code and deduplicate identical subexpressions. No
            // expression parsing, topology work or graph allocation per frame.
            int lower(int index, MaterialProgram &program, std::vector<int> &map, int depth = 0)
            {
                if (index == 0 || !error.empty()) return 0;
                if (map[index]) return map[index];
                if (depth >= GS_GRAPH_LIMIT) return fail("Shader exceeds 24 live instructions.");
                auto word = words[index];
                if (word.x != GS_OP_COLOR)
                {
                    word.y = float(lower(int(word.y), program, map, depth + 1));
                    word.z = float(lower(int(word.z), program, map, depth + 1));
                    word.w = float(lower(int(word.w), program, map, depth + 1));
                }
                for (int i = 0; i < program.count; ++i)
                {
                    const auto &v = program.code.instructions[i];
                    if (v.x == word.x && v.y == word.y && v.z == word.z && v.w == word.w)
                        return map[index] = i + 1;
                }
                if (program.count == GS_GRAPH_LIMIT) return fail("Shader exceeds 24 live instructions.");
                program.code.instructions[program.count++] = word;
                return map[index] = program.count;
            }
        };

        bool validPosition(Math::Vec2 p)
        {
            return std::abs(p.x) <= 10000.f && std::abs(p.y) <= 10000.f;
        }
    }

    MaterialProgramPtr compileMaterialGraph(const MaterialGraph &graph, std::string &error)
    {
        error.clear();
        if (graph.nodes.size() > MaterialGraph::max_nodes || !validPosition(graph.output_position))
        {
            error = "Invalid output position or more than 32 nodes.";
            return {};
        }
        Compiler c;
        for (const auto &n : graph.nodes)
        {
            if (n.id <= 0 || n.id > 1000000 || !c.nodes.emplace(n.id, &n).second || !materialOp(n.op) ||
                !validPosition(n.position) || n.expression.size() > MaterialGraph::max_expression ||
                n.expression.find('\0') != std::string::npos ||
                !std::all_of(n.value.begin(), n.value.end(), [](float x) { return std::abs(x) <= 65504.f; }))
            {
                error = "Invalid or duplicate node #" + std::to_string(n.id) + " (" + n.op + ")";
                return {};
            }
        }
        for (const auto &n : graph.nodes) c.visit(n.id);
        auto program = std::make_shared<MaterialProgram>();
        std::vector<int> map(c.words.size());
        float outputs[4];
        for (int i = 0; i < 4; ++i)
            outputs[i] = float(c.lower(c.visit(graph.outputs[i]), *program, map));
        if (!c.error.empty()) { error = c.error; return {}; }
        program->code.outputs = {outputs[0], outputs[1], outputs[2], outputs[3]};
        program->graph = graph;
        return program;
    }

    Json MaterialGraph::serialize() const
    {
        Json doc{{"version", 1}, {"enabled", enabled}, {"nodes", Json::array()},
                 {"output_position", {output_position.x, output_position.y}}, {"outputs", Json::object()}};
        for (const auto &n : nodes)
        {
            Json j{{"id", n.id}, {"op", n.op}, {"position", {n.position.x, n.position.y}}};
            if (n.op == "color") j["value"] = n.value;
            if (n.op == "value") j["value"] = n.value[0];
            if (n.op == "expression") j["expression"] = n.expression;
            const auto *op = materialOp(n.op);
            const int count = op ? op->inputs : 0;
            if (count) j["inputs"] = std::vector<int>(n.inputs.begin(), n.inputs.begin() + count);
            doc["nodes"].push_back(std::move(j));
        }
        for (int i = 0; i < 4; ++i) if (outputs[i]) doc["outputs"][channels[i]] = outputs[i];
        return doc;
    }

    MaterialProgramPtr loadMaterialGraph(const Json &doc, std::string &error)
    {
        error = "Expected material graph version 1, nodes and outputs.";
        if (!doc.is_object() || !doc.contains("version") || doc["version"] != 1 ||
            !doc.contains("nodes") || !doc["nodes"].is_array() || doc["nodes"].size() > MaterialGraph::max_nodes ||
            !doc.contains("outputs") || !doc["outputs"].is_object()) return {};
        MaterialGraph graph;
        if (doc.contains("enabled"))
        {
            if (!doc["enabled"].is_boolean()) return {};
            graph.enabled = doc["enabled"].get<bool>();
        }
        auto position = [](const Json &j, Math::Vec2 &p) {
            if (!j.is_array() || j.size() != 2 || !j[0].is_number() || !j[1].is_number()) return false;
            p = {j[0].get<float>(), j[1].get<float>()};
            return validPosition(p);
        };
        auto id = [](const Json &j) { return j.is_number_integer() && j >= 0 && j <= 1000000; };
        if (doc.contains("output_position") && !position(doc["output_position"], graph.output_position)) return {};
        for (const auto &j : doc["nodes"])
        {
            error = "Invalid graph node at index " + std::to_string(graph.nodes.size());
            if (!j.is_object() || !j.contains("id") || !id(j["id"]) || !j.contains("op") || !j["op"].is_string()) return {};
            MaterialNode n;
            n.id = j["id"].get<int>();
            n.op = j["op"].get<std::string>();
            n.position = {float(graph.nodes.size() % 3 * 156), float(graph.nodes.size() / 3 * 100)};
            const auto *op = materialOp(n.op);
            if (!op || (j.contains("position") && !position(j["position"], n.position))) return {};
            if (j.contains("inputs"))
            {
                const auto &inputs = j["inputs"];
                if (!inputs.is_array() || inputs.size() > size_t(op->inputs)) return {};
                for (size_t i = 0; i < inputs.size(); ++i)
                {
                    if (!id(inputs[i])) return {};
                    n.inputs[i] = inputs[i].get<int>();
                }
            }
            if (n.op == "expression")
            {
                if (!j.contains("expression") || !j["expression"].is_string()) return {};
                n.expression = j["expression"].get<std::string>();
            }
            if (n.op == "color" || n.op == "value")
            {
                if (!j.contains("value")) return {};
                const auto &value = j["value"];
                if (n.op == "value")
                {
                    if (!value.is_number()) return {};
                    n.value[0] = value.get<float>();
                }
                else
                {
                    if (!value.is_array() || value.size() != 3) return {};
                    for (int i = 0; i < 3; ++i)
                    {
                        if (!value[i].is_number()) return {};
                        n.value[i] = value[i].get<float>();
                    }
                }
            }
            graph.nodes.push_back(std::move(n));
        }
        for (auto it = doc["outputs"].begin(); it != doc["outputs"].end(); ++it)
        {
            error = "Invalid material output: " + it.key();
            int i = 0;
            while (i < 4 && it.key() != MaterialGraph::channels[i]) ++i;
            if (i == 4 || !id(it.value())) return {};
            graph.outputs[i] = it.value().get<int>();
        }
        return compileMaterialGraph(graph, error);
    }
}
