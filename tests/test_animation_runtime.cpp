#include "test_framework.hpp"

#include "animation/animation_io.hpp"
#include "animation/animation_player.hpp"
#include "animation/animation_tree.hpp"

using namespace Genesis;
using namespace Genesis::Animation;

namespace
{
    std::shared_ptr<AnimationClip> vecClip(const std::string &name, float duration, LoopMode loop, float end = 1.0f)
    {
        auto clip = std::make_shared<AnimationClip>();
        clip->name = name; clip->duration = duration; clip->loop_mode = loop;
        AnimationTrack track; track.node_index = 0; track.channel = Channel::Position;
        track.addKey({0.0f, Math::Vec3(0.0f)});
        track.addKey({duration, Math::Vec3(end, 0, 0)});
        clip->tracks.push_back(track);
        return clip;
    }
}

TEST(animation, interpolation_loops_and_events)
{
    AnimationTrack track;
    track.channel = Channel::Value; track.property = "weight";
    track.addKey({0.0f, 0.0f}); track.addKey({1.0f, 2.0f});
    AnimationValue value;
    CHECK(track.sample(0.25f, value));
    CHECK_NEAR(std::get<float>(value), 0.5f, 1e-5);
    track.interpolation = Interpolation::Nearest;
    CHECK(track.sample(0.25f, value));
    CHECK_NEAR(std::get<float>(value), 0.0f, 1e-5);
    track.interpolation = Interpolation::Cubic;
    track.keys[0].out_tangent = 0.0f; track.keys[1].in_tangent = 0.0f;
    CHECK(track.sample(0.5f, value));
    CHECK_NEAR(std::get<float>(value), 1.0f, 1e-5);

    auto clip = vecClip("loop", 1.0f, LoopMode::Repeat);
    clip->events.push_back({0.0f, "start", 1.0f, 0});
    clip->events.push_back({0.5f, "half", 2.0f, 0});
    CHECK_NEAR(clip->resolveTime(1.25f), 0.25f, 1e-5);
    CHECK_NEAR(clip->resolveTime(-0.25f), 0.75f, 1e-5);
    std::vector<AnimationEvent> events;
    clip->collectEvents(0.25f, 1.75f, events);
    CHECK(events.size() >= 3);
    clip->loop_mode = LoopMode::PingPong;
    CHECK_NEAR(clip->resolveTime(1.25f), 0.75f, 1e-5);
}

TEST(animation, player_crossfade_and_callback_reentrancy)
{
    AnimationLibrary library;
    auto a = vecClip("A", 1.0f, LoopMode::None, 1.0f);
    auto b = vecClip("B", 1.0f, LoopMode::Repeat, 3.0f);
    CHECK(library.add(a)); CHECK(library.add(b));
    AnimationPlayer player(&library);
    CHECK(player.play("A"));
    CHECK(player.crossFade("B", 0.5f));
    player.advance(0.25f);
    CHECK_NEAR(player.currentWeight(), 0.5f, 1e-4);
    CHECK_EQ(player.activeFades().size(), 2u);
    AnimationPose blended = player.evaluate();
    CHECK(blended.nodes.count(0) != 0);
    CHECK_NEAR(blended.nodes[0].position.x, 0.5f, 1e-3);
    player.advance(0.75f);
    CHECK_NEAR(player.currentWeight(), 1.0f, 1e-4);

    CHECK(player.play("A"));
    AnimationPlayerCallbacks callbacks;
    callbacks.finished = [&](const std::string &) { player.play("B"); };
    player.setCallbacks(callbacks);
    player.advance(1.1f);
    CHECK_EQ(player.currentClip(), std::string("B"));
    CHECK(!player.isFinished());
}

TEST(animation, root_motion_accumulates_loop_seams)
{
    AnimationLibrary library;
    CHECK(library.add(vecClip("Run", 1.0f, LoopMode::Repeat, 1.0f)));
    AnimationPlayer player(&library);
    RootMotionSettings settings; settings.enabled = true; settings.node_index = 0;
    player.setRootMotion(settings);
    CHECK(player.play("Run"));
    player.advance(2.5f);
    const RootMotionDelta delta = player.consumeRootMotion();
    CHECK_NEAR(delta.position.x, 2.5f, 1e-3);
    CHECK_NEAR(player.consumeRootMotion().position.x, 0.0f, 1e-6);
    player.seek(1.0f);
    player.setSpeed(-1.0f);
    player.advance(1.0f);
    CHECK_NEAR(player.consumeRootMotion().position.x, -1.0f, 1e-3);
}

TEST(animation, additive_pose_and_state_machine_travel)
{
    AnimationPose base, animated, reference;
    base.nodes[0].position = Math::Vec3(1, 0, 0); base.nodes[0].mask = NodePose::PositionMask;
    reference.nodes[0].position = Math::Vec3(0, 0, 0); reference.nodes[0].mask = NodePose::PositionMask;
    animated.nodes[0].position = Math::Vec3(0, 2, 0); animated.nodes[0].mask = NodePose::PositionMask;
    AnimationPose result = additiveBlend(base, animated, reference, 0.5f);
    CHECK_NEAR(result.nodes[0].position.x, 1.0f, 1e-5);
    CHECK_NEAR(result.nodes[0].position.y, 1.0f, 1e-5);

    AnimationLibrary library;
    CHECK(library.add(vecClip("Idle", 1.0f, LoopMode::Repeat)));
    CHECK(library.add(vecClip("Walk", 1.0f, LoopMode::Repeat)));
    CHECK(library.add(vecClip("Death", 1.0f, LoopMode::None)));
    AnimationStateMachine machine;
    machine.states = {{"Idle", "Idle", 1}, {"Walk", "Walk", 1}, {"Death", "Death", 1}};
    machine.transitions = {{"Idle", "Walk", TransitionMode::Immediate, AdvanceMode::Enabled, 0.2f, 1, true, ""},
                           {"Walk", "Death", TransitionMode::Immediate, AdvanceMode::Auto, 0.0f, 1, true, "dead"}};
    CHECK(machine.start("Idle", library));
    CHECK(machine.travel("Walk"));
    machine.evaluate(library, 0.1f);
    CHECK_EQ(machine.currentState(), std::string("Walk"));
    machine.evaluate(library, 0.25f); // complete the active crossfade first
    machine.setCondition("dead", true);
    machine.evaluate(library, 0.1f);
    CHECK_EQ(machine.currentState(), std::string("Death"));
    CHECK(machine.validate(nullptr));
}

TEST(animation, json_clip_and_tree_roundtrip)
{
    auto clip = vecClip("Editable", 2.0f, LoopMode::Repeat);
    clip->events.push_back({0.5f, "Transform.mark", 1.0f, -1});
    const std::string text = clipToJson(*clip);
    std::shared_ptr<AnimationClip> loaded;
    std::string error;
    CHECK(clipFromJson(text, loaded, &error));
    CHECK(loaded && loaded->name == "Editable");
    CHECK(loaded && loaded->tracks.size() == 1 && loaded->events.size() == 1);
    CHECK(!clipFromJson("{not valid", loaded, &error));

    auto machine = std::make_shared<StateMachineNode>();
    machine->machine.states = {{"Idle", "Editable", 1.0f}};
    AnimationTree tree; tree.root = machine;
    AnimationTree restored;
    CHECK(treeFromJson(treeToJson(tree), restored, &error));
    CHECK(restored.root != nullptr);
    CHECK(dynamic_cast<StateMachineNode *>(restored.root.get()) != nullptr);

    auto cycle_a = std::make_shared<Blend2Node>();
    auto cycle_b = std::make_shared<Blend2Node>();
    cycle_a->a = cycle_b; cycle_b->a = cycle_a;
    restored.root = cycle_a;
    CHECK(!restored.validate(&error));
}

TEST(animation, blend_space_1d_anystate_float_conditions_and_exact_cycle_root_motion)
{
    AnimationLibrary library;
    auto c0 = std::make_shared<AnimationClip>();
    c0->name = "Zero"; c0->duration = 1.0f; c0->loop_mode = LoopMode::Repeat;
    {
        AnimationTrack tr; tr.node_index = 0; tr.channel = Channel::Position;
        tr.addKey({0.0f, Math::Vec3(0.0f, 0.0f, 0.0f)});
        tr.addKey({1.0f, Math::Vec3(0.0f, 0.0f, 0.0f)});
        c0->tracks.push_back(tr);
    }
    auto c1 = std::make_shared<AnimationClip>();
    c1->name = "Mid"; c1->duration = 1.0f; c1->loop_mode = LoopMode::Repeat;
    {
        AnimationTrack tr; tr.node_index = 0; tr.channel = Channel::Position;
        tr.addKey({0.0f, Math::Vec3(2.0f, 0.0f, 0.0f)});
        tr.addKey({1.0f, Math::Vec3(2.0f, 0.0f, 0.0f)});
        c1->tracks.push_back(tr);
    }
    auto c2 = std::make_shared<AnimationClip>();
    c2->name = "Fast"; c2->duration = 1.0f; c2->loop_mode = LoopMode::Repeat;
    {
        AnimationTrack tr; tr.node_index = 0; tr.channel = Channel::Position;
        tr.addKey({0.0f, Math::Vec3(0.0f, 0.0f, 0.0f)});
        tr.addKey({1.0f, Math::Vec3(4.0f, 0.0f, 0.0f)});
        c2->tracks.push_back(tr);
    }
    CHECK(library.add(c0));
    CHECK(library.add(c1));
    CHECK(library.add(c2));

    // Exact whole-cycle step [0, duration] must preserve full root-motion displacement.
    AnimationPlayer player;
    player.setLibrary(&library);
    RootMotionSettings rm; rm.enabled = true; rm.node_index = 0; rm.extract_position = true;
    player.setRootMotion(rm);
    CHECK(player.play("Fast"));
    player.advance(1.0f);
    CHECK_NEAR(player.consumeRootMotion().position.x, 4.0f, 1e-4);

    // BlendSpace1D parameter interpolation + JSON roundtrip.
    auto n0 = std::make_shared<ClipNode>(); n0->clip = "Zero";
    auto n1 = std::make_shared<ClipNode>(); n1->clip = "Mid";
    auto bs = std::make_shared<BlendSpace1DNode>();
    bs->parameter = "speed";
    bs->addPoint(0.0f, n0);
    bs->addPoint(1.0f, n1);
    AnimationTree tree;
    tree.setLibrary(&library);
    tree.root = bs;
    tree.setParameter("speed", 0.25f);
    std::string err;
    CHECK(tree.validate(&err));
    AnimationPose blended = tree.advance(0.0f);
    CHECK_NEAR(blended.nodes[0].position.x, 0.5f, 1e-4);

    AnimationTree restored;
    CHECK(treeFromJson(treeToJson(tree), restored, &err));
    restored.setLibrary(&library);
    restored.setParameter("speed", 0.75f);
    CHECK_NEAR(restored.advance(0.0f).nodes[0].position.x, 1.5f, 1e-4);

    // Any-state wildcard ("*") and float comparison conditions.
    AnimationStateMachine sm;
    sm.states = {{"Zero", "Zero", 1.0f}, {"Mid", "Mid", 1.0f}, {"Fast", "Fast", 1.0f}};
    sm.transitions = {
        {"Zero", "Mid", TransitionMode::Immediate, AdvanceMode::Auto, 0.0f, 1, true, "speed >= 0.5"},
        {"*", "Fast", TransitionMode::Immediate, AdvanceMode::Auto, 0.0f, 0, true, "panic"}
    };
    CHECK(sm.validate(&err));
    CHECK(sm.start("Zero", library));
    sm.setFloat("speed", 0.6f);
    sm.evaluate(library, 0.05f);
    CHECK_EQ(sm.currentState(), std::string("Mid"));
    sm.trigger("panic");
    sm.evaluate(library, 0.05f);
    CHECK_EQ(sm.currentState(), std::string("Fast"));

    // Catmull-Rom auto tangents.
    AnimationTrack cubic_track;
    cubic_track.channel = Channel::Value;
    cubic_track.property = "alpha";
    cubic_track.addKey({0.0f, 0.0f});
    cubic_track.addKey({1.0f, 1.0f});
    cubic_track.addKey({2.0f, 0.0f});
    cubic_track.computeAutoTangents();
    CHECK(cubic_track.interpolation == Interpolation::Cubic);
    CHECK_NEAR(std::get<float>(cubic_track.keys[1].in_tangent), 0.0f, 1e-5);
}

TEST(animation, blend_space_2d_bone_masks_nested_state_motion_and_events)
{
    AnimationLibrary library;
    auto makeTwoBoneClip = [](const std::string &name, float duration, LoopMode loop, float b0x, float b2y) {
        auto clip = std::make_shared<AnimationClip>();
        clip->name = name; clip->duration = duration; clip->loop_mode = loop;
        AnimationTrack t0; t0.node_index = 0; t0.channel = Channel::Position;
        t0.addKey({0.0f, Math::Vec3(b0x, 0.0f, 0.0f)});
        t0.addKey({duration, Math::Vec3(b0x, 0.0f, 0.0f)});
        AnimationTrack t2; t2.node_index = 2; t2.channel = Channel::Position;
        t2.addKey({0.0f, Math::Vec3(0.0f, b2y, 0.0f)});
        t2.addKey({duration, Math::Vec3(0.0f, b2y, 0.0f)});
        clip->tracks.push_back(t0);
        clip->tracks.push_back(t2);
        return clip;
    };
    auto idle = makeTwoBoneClip("Idle", 1.0f, LoopMode::Repeat, 0.0f, 0.0f);
    auto walk = makeTwoBoneClip("Walk", 1.0f, LoopMode::Repeat, 2.0f, 0.0f);
    walk->events.push_back({0.25f, "footstep", std::string("left"), 0});
    auto run = makeTwoBoneClip("Run", 1.0f, LoopMode::Repeat, 4.0f, 0.0f);
    auto wave = makeTwoBoneClip("Wave", 1.0f, LoopMode::None, 10.0f, 3.0f);
    wave->events.push_back({0.4f, "wave_peak", 1.0f, 2});
    CHECK(library.add(idle));
    CHECK(library.add(walk));
    CHECK(library.add(run));
    CHECK(library.add(wave));

    // 1. BlendSpace2D exact point + symmetric midpoint blending + JSON roundtrip
    auto bs2 = std::make_shared<BlendSpace2DNode>();
    bs2->parameter_x = "mx"; bs2->parameter_y = "my";
    auto p_idle = std::make_shared<ClipNode>(); p_idle->clip = "Idle";
    auto p_walk = std::make_shared<ClipNode>(); p_walk->clip = "Walk";
    auto p_run = std::make_shared<ClipNode>(); p_run->clip = "Run";
    bs2->addPoint(Math::Vec2(0.0f, 0.0f), p_idle);
    bs2->addPoint(Math::Vec2(1.0f, 0.0f), p_walk);
    bs2->addPoint(Math::Vec2(0.0f, 1.0f), p_run);
    AnimationTree bs2_tree;
    bs2_tree.setLibrary(&library);
    bs2_tree.root = bs2;
    std::string err;
    CHECK(bs2_tree.validate(&err));
    bs2_tree.setParameter("mx", 1.0f); bs2_tree.setParameter("my", 0.0f);
    AnimationPose exact = bs2_tree.advance(0.3f);
    CHECK_NEAR(exact.nodes[0].position.x, 2.0f, 1e-4);
    CHECK_EQ(exact.events.size(), 1u);
    CHECK_EQ(exact.events[0].name, std::string("footstep"));
    bs2_tree.setParameter("mx", 0.5f); bs2_tree.setParameter("my", 0.0f);
    AnimationPose mid2d = bs2_tree.advance(0.0f);
    CHECK(mid2d.nodes[0].position.x > 0.7f && mid2d.nodes[0].position.x < 1.8f);

    AnimationTree bs2_restored;
    CHECK(treeFromJson(treeToJson(bs2_tree), bs2_restored, &err));
    bs2_restored.setLibrary(&library);
    CHECK_NEAR(bs2_restored.getParameter("mx", -1.0f), 0.5f, 1e-5);

    // 2. Blend2 bone mask + weight_parameter: bone 2 blends to Wave (y=3), bone 0 stays Walk (x=2)
    auto masked_b2 = std::make_shared<Blend2Node>();
    auto base_walk = std::make_shared<ClipNode>(); base_walk->clip = "Walk";
    auto over_wave = std::make_shared<ClipNode>(); over_wave->clip = "Wave";
    masked_b2->a = base_walk;
    masked_b2->b = over_wave;
    masked_b2->weight = 0.0f;
    masked_b2->weight_parameter = "upper_w";
    masked_b2->filter_enabled = true;
    masked_b2->bone_mask = {2};
    AnimationTree mask_tree;
    mask_tree.setLibrary(&library);
    mask_tree.root = masked_b2;
    mask_tree.setParameter("upper_w", 1.0f);
    CHECK(mask_tree.validate(&err));
    AnimationPose mp = mask_tree.advance(0.45f);
    CHECK_NEAR(mp.nodes[0].position.x, 2.0f, 1e-4);
    CHECK_NEAR(mp.nodes[2].position.y, 3.0f, 1e-4);
    // Both base footstep (0.25s) and upper-body wave_peak (0.40s) events propagate!
    CHECK_EQ(mp.events.size(), 2u);

    // 3. StateMachine with nested BlendSpace1D motion + editor_pos + tree parameter/trigger sync + JSON roundtrip
    auto bs1 = std::make_shared<BlendSpace1DNode>();
    bs1->parameter = "speed";
    auto c0 = std::make_shared<ClipNode>(); c0->clip = "Idle";
    auto c1 = std::make_shared<ClipNode>(); c1->clip = "Walk";
    auto c2 = std::make_shared<ClipNode>(); c2->clip = "Run";
    bs1->addPoint(0.0f, c0); bs1->addPoint(0.5f, c1); bs1->addPoint(1.0f, c2);

    auto sm_node = std::make_shared<StateMachineNode>();
    sm_node->machine.states = {
        {"Locomotion", "Idle", 1.0f, bs1, Math::Vec2(100.0f, 80.0f), true},
        {"Wave", "Wave", 1.0f, nullptr, Math::Vec2(320.0f, 80.0f), true}
    };
    sm_node->machine.transitions = {
        {"Locomotion", "Wave", TransitionMode::Immediate, AdvanceMode::Auto, 0.2f, 1, true, "wave"},
        {"Wave", "Locomotion", TransitionMode::AtEnd, AdvanceMode::Auto, 0.1f, 1, true, ""}
    };
    AnimationTree sm_tree;
    sm_tree.setLibrary(&library);
    sm_tree.initial_state = "Locomotion";
    sm_tree.setParameter("speed", 0.5f);
    sm_tree.setBool("dead", false);
    sm_tree.setClipEvents("Run", {{0.2f, "sprint_step", std::string("r"), 0}});
    sm_tree.root = sm_node;
    CHECK(sm_tree.validate(&err));

    AnimationPose loco_pose = sm_tree.advance(0.3f);
    CHECK_NEAR(loco_pose.nodes[0].position.x, 2.0f, 1e-4);
    CHECK_EQ(sm_node->machine.currentState(), std::string("Locomotion"));
    CHECK_EQ(loco_pose.events.size(), 1u);
    CHECK_EQ(loco_pose.events[0].name, std::string("footstep"));

    // Trigger synced from AnimationTree transitions out of nested BlendSpace state into Wave
    sm_tree.trigger("wave");
    AnimationPose blend_pose = sm_tree.advance(0.1f);
    CHECK_EQ(sm_node->machine.currentState(), std::string("Wave"));
    CHECK(sm_node->machine.transitioning());
    CHECK(!sm_tree.hasTrigger("wave"));
    CHECK(blend_pose.nodes[0].position.x > 1.9f);

    // AtEnd automatically returns from Wave to Locomotion once clip duration - fade is reached (even for Repeat clips)
    wave->loop_mode = LoopMode::Repeat;
    for (int i = 0; i < 12; ++i) sm_tree.advance(0.1f);
    CHECK_EQ(sm_node->machine.currentState(), std::string("Locomotion"));

    // JSON roundtrip preserves nested motion, editor_pos, parameters, bool_parameters and clip_events
    AnimationTree sm_restored;
    CHECK(treeFromJson(treeToJson(sm_tree), sm_restored, &err));
    CHECK_EQ(sm_restored.initial_state, std::string("Locomotion"));
    CHECK_NEAR(sm_restored.getParameter("speed", -1.0f), 0.5f, 1e-5);
    CHECK(sm_restored.hasBool("dead") && !sm_restored.getBool("dead", true));
    CHECK(sm_restored.clipEvents().count("Run") == 1u);
    auto *rsm = findStateMachine(sm_restored.root);
    CHECK(rsm != nullptr && rsm->states.size() == 2u);
    CHECK(rsm && rsm->states[0].motion != nullptr && rsm->states[0].has_editor_pos);
    CHECK(rsm && std::fabs(rsm->states[0].editor_pos.x - 100.0f) < 1e-4f);
}
