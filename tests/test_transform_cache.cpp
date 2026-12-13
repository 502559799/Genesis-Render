#include "test_framework.hpp"
#include "ecs/systems.hpp"

using Genesis::Entity;
using Genesis::World;
namespace ECS = Genesis::ECS;
namespace Math = Genesis::Math;

namespace
{
    using Transform = ECS::TransformComponent;

    Entity node(World &world, float x, Entity parent = {})
    {
        const auto e = world.createEntity();
        world.addComponent<Transform>(e).setPosition({x, 0, 0});
        if (parent.valid()) world.setParent(e, parent);
        return e;
    }
}

TEST(transform_cache, static_frames_and_dirty_subtrees)
{
    World world;
    ECS::TransformSystem system;
    const auto root = node(world, 10);
    const auto branch = node(world, 2, root);
    const auto leaf = node(world, 1, branch);
    const auto sibling = node(world, 4, root);
    system.update(world, 0);
    CHECK_EQ(system.lastRecomputedCount(), 4u);
    const auto sibling_revision = world.getComponent<Transform>(sibling)->world_revision;
    system.update(world, 0);
    CHECK_EQ(system.lastUpdatedCount(), 4u);
    CHECK_EQ(system.lastRecomputedCount(), 0u);

    world.getComponent<Transform>(branch)->setScale({3, 1, 1});
    system.update(world, 0);
    CHECK_EQ(system.lastRecomputedCount(), 2u);
    CHECK_EQ(world.getComponent<Transform>(sibling)->world_revision, sibling_revision);
    CHECK_NEAR(world.getComponent<Transform>(leaf)->worldPosition().x, 15, 1e-5);

    world.getComponent<Transform>(leaf)->setPosition({2, 0, 0});
    system.update(world, 0);
    CHECK_EQ(system.lastRecomputedCount(), 1u);
    CHECK_NEAR(world.getComponent<Transform>(leaf)->worldPosition().x, 18, 1e-5);
}

TEST(transform_cache, manual_matrix_and_gizmo_writeback)
{
    World world;
    ECS::TransformSystem system;
    const auto root = node(world, 1);
    const auto child = node(world, 2, root);
    system.update(world, 0);
    auto *t = world.getComponent<Transform>(root);
    t->local_matrix = Math::Mat4::translate({5, 0, 0});
    t->world_dirty = true;
    system.update(world, 0);
    CHECK_NEAR(world.getComponent<Transform>(child)->worldPosition().x, 7, 1e-5);

    // setEntityWorldTRS previews a matrix immediately, consuming both dirty flags.
    t->setPosition({9, 0, 0});
    t->refreshLocalMatrix();
    t->world_matrix = t->local_matrix;
    t->world_dirty = false;
    system.update(world, 0);
    CHECK_NEAR(world.getComponent<Transform>(child)->worldPosition().x, 11, 1e-5);
    system.update(world, 0);
    CHECK_EQ(system.lastRecomputedCount(), 0u);
}

TEST(transform_cache, reparent_and_transform_pool_changes)
{
    World world;
    ECS::TransformSystem system;
    const auto a = node(world, 10);
    const auto b = node(world, 20);
    const auto child = node(world, 2, a);
    const auto leaf = node(world, 1, child);
    system.update(world, 0);
    world.setParent(child, b);
    system.update(world, 0);
    CHECK_EQ(system.lastRecomputedCount(), 2u);
    CHECK_NEAR(world.getComponent<Transform>(leaf)->worldPosition().x, 23, 1e-5);

    // No Transform on the immediate parent: use local space, as for a root.
    world.setParent(b, a);
    world.removeComponent<Transform>(b);
    system.update(world, 0);
    CHECK_EQ(system.lastUpdatedCount(), 3u);
    CHECK_NEAR(world.getComponent<Transform>(leaf)->worldPosition().x, 3, 1e-5);
    world.addComponent<Transform>(b).setPosition({30, 0, 0});
    system.update(world, 0);
    CHECK_NEAR(world.getComponent<Transform>(leaf)->worldPosition().x, 43, 1e-5);
    world.removeComponent<Transform>(b);
    world.addComponent<Transform>(b).setPosition({40, 0, 0});
    system.update(world, 0);
    CHECK_NEAR(world.getComponent<Transform>(leaf)->worldPosition().x, 53, 1e-5);
}

TEST(transform_cache, reused_ids_and_world_clear)
{
    World world;
    ECS::TransformSystem system;
    const auto parent = node(world, 10);
    const auto child = node(world, 2, parent);
    system.update(world, 0);
    world.setParent(child, {});
    world.destroyEntity(parent);
    const auto replacement = node(world, 20);
    CHECK_EQ(replacement.id, parent.id);
    CHECK(replacement != parent);
    world.setParent(child, replacement);
    system.update(world, 0);
    CHECK_NEAR(world.getComponent<Transform>(child)->worldPosition().x, 22, 1e-5);

    world.clear();
    const auto first = node(world, 4);
    const auto second = node(world, 50);
    world.setParent(first, second);
    system.update(world, 0);
    CHECK_EQ(system.lastRecomputedCount(), 2u);
    CHECK_NEAR(world.getComponent<Transform>(first)->worldPosition().x, 54, 1e-5);
    world.clear();
    system.update(world, 0);
    CHECK_EQ(system.lastUpdatedCount(), 0u);
    CHECK_EQ(system.lastRecomputedCount(), 0u);
}
