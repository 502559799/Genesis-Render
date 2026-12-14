#pragma once

#include <array>
#include <string>

namespace Genesis::Editor::Studio
{
    struct Template
    {
        const char *id;
        const char *title;
        const char *controls;
    };

    inline constexpr std::array<Template, 5> templates{{
        {"2d_top_down", "Neon Dodge", "Space to start / retry. Dodge the waves with WASD or the arrow keys."},
        {"2d_arcade", "Arcade", "Space to start. Collect targets with WASD or the arrow keys."},
        {"2d_platformer", "Platformer", "Run with A/D or the arrow keys. Jump with Space."},
        {"2d_ui_card", "Card Duel", "Use the on-screen cards to attack, block or recover."},
        {"3d_physics_arcade", "3D Arcade", "Move with A/D or the arrow keys. Jump with Space inside the moving zone to score."}
    }};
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
