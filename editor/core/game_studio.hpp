#pragma once

#include <array>
#include <string>
#include <vector>

namespace Genesis::Editor::Studio
{
    struct Template
    {
        std::string id, title, controls;
        std::vector<std::string> modules;
    };

    extern const std::vector<Template> templates;
    const std::string &moduleDescription(const std::string &name);
    inline constexpr std::array<const char *, 4> themes{"neon", "ocean", "sunset", "forest"};

    struct Design
    {
        std::string archetype = templates[0].id;
        std::string theme = themes[0];
        float speed = 1.f;
        float difficulty = 1.f;
        int points = 10;
    };

    struct Proposal
    {
        Design design;
        std::string message;
        bool changed = false;
    };

    // Local template controls never use the network. Code generation lives in AgentTask.
    bool valid(const Design &design);
    bool parseModelPlan(const std::string &text, Design &out);
    Proposal propose(const std::string &prompt, const Design &base, bool lock_template);

    struct Project
    {
        std::string scene;
        Design design;
    };

    bool create(const std::string &directory, const std::string &title, const Design &design,
                Project &project, std::string &error);
    bool read(const std::string &scene, Project &project);
    // Compare the previous settings before replacing only the generated module.
    bool revise(Project &project, const Design &design, std::string &error);
}
