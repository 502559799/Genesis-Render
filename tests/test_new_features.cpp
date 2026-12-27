/*
 * Genesis Render - tests for the v4 extensions:
 *   asset packages, JSON scene loading, V8 JavaScript, physics and gaussian
 *   splat parsing / projection.
 */
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"

#include "ecs/components.hpp"
#include "physics/physics.hpp"
#include "renderer/gaussian_splat.hpp"
#include "resource/asset_package.hpp"
#include "resource/resource_types.hpp"
#include "animation/animation_system.hpp"
#include "api/compute_api.hpp"
#include "api/encoder_decoder_api.hpp"
#include "api/ray_tracing_api.hpp"
#include "api/rendering_api.hpp"
#include "media/media_player.hpp"
#include "reflection/engine_bindings.hpp"
#include "scene/scene_loader.hpp"
#include "script/js_system.hpp"

#include <cmath>
#include <cstring>
#include <zlib.h>
#include <string>
#include <vector>

using namespace Genesis;

namespace
{
    ECS::Entity addBody(ECS::World &world, const std::string &name, const Math::Vec3 &position,
                        ECS::BodyType type, const ECS::ColliderComponent *collider)
    {
        ECS::Entity e = world.createEntity(name);
        ECS::TransformComponent t;
        t.position = position;
        world.addComponent<ECS::TransformComponent>(e, t);
        ECS::RigidBodyComponent rb;
        rb.type = type;
        rb.linear_damping = 0.0f;
        rb.angular_damping = 0.0f;
        rb.restitution = 0.0f;
        rb.friction = 0.8f;
        world.addComponent<ECS::RigidBodyComponent>(e, rb);
        if (collider) world.addComponent<ECS::ColliderComponent>(e, *collider);
        return e;
    }

    void simulate(Physics::PhysicsSystem &physics, ECS::World &world, float seconds)
    {
        const float dt = 1.0f / 60.0f;
        for (float t = 0.0f; t < seconds; t += dt) physics.update(world, dt);
    }
} // namespace

//======================================================================
// Asset package
//======================================================================
TEST(package, cascade_loads_and_validates)
{
    AssetPackage package;
    std::string error;
    CHECK(package.loadFromFile(gpu_test::assetPath("packages/cascade.gpkg"), &error));
    CHECK(package.loaded());
    CHECK_EQ(package.name(), "cascade");
    CHECK(package.entries().size() >= 20);
    CHECK(package.find("package.json") != nullptr);
    CHECK(package.find("scenes/cascade.scene.json") != nullptr);
    CHECK(package.find("materials/crate.material.json") != nullptr);
    CHECK(package.find("scripts/cascade.js") != nullptr);
    CHECK(package.find("scripts/cascade.lua") != nullptr);
    CHECK(package.find("config/game.json") != nullptr);
    CHECK(package.find("textures/checker_albedo.png") != nullptr);
    CHECK(package.find("shaders/generated/pbr_mesh.vert.spv") != nullptr);
    CHECK(package.find("shaders/generated/pbr_mesh.vert.metal") != nullptr);

    std::string config;
    CHECK(package.readText("config/game.json", config));
    CHECK(config.find("target_score") != std::string::npos);
    std::string shader;
    CHECK(package.readText("shaders/generated/pbr_mesh.metal", shader) == false); // not shipped under this name
    CHECK(package.readText("shaders/generated/pbr_mesh.vert.metal", shader));

    std::string extract_dir = "/tmp/genesis_package_test";
    CHECK(package.extractAll(extract_dir, &error));
    CHECK(ResourceIO::fileExists(ResourceIO::joinPath(extract_dir, "scripts/cascade.js")));
}

TEST(package, rejects_non_packages)
{
    AssetPackage package;
    std::string error;
    CHECK(!package.loadFromFile(gpu_test::assetPath("textures/checker_albedo.png"), &error));
    CHECK(!error.empty());
}

//======================================================================
// Physics
//======================================================================
TEST(physics, free_fall_and_gravity)
{
    ECS::World world;
    Physics::PhysicsSystem physics;
    CHECK(physics.initialize(&world));
    physics.settings().sleeping = false;
    ECS::Entity body = addBody(world, "falling", Math::Vec3(0, 10, 0), ECS::BodyType::Dynamic, nullptr);
    simulate(physics, world, 1.0f);
    const ECS::TransformComponent *t = world.getComponent<ECS::TransformComponent>(body);
    const ECS::RigidBodyComponent *rb = world.getComponent<ECS::RigidBodyComponent>(body);
    CHECK(t != nullptr);
    CHECK(t->position.y < 6.0f); // 10 - 0.5 g t^2 ~ 5.1
    CHECK(rb != nullptr && rb->linear_velocity.y < -8.0f);
}

TEST(physics, sphere_rests_on_plane)
{
    ECS::World world;
    Physics::PhysicsSystem physics;
    CHECK(physics.initialize(&world));
    physics.settings().sleeping = false;
    ECS::ColliderComponent plane;
    plane.shape = ECS::ColliderShape::Plane;
    ECS::Entity ground = addBody(world, "ground", Math::Vec3(0, 0, 0), ECS::BodyType::Static, &plane);
    (void)ground;
    ECS::ColliderComponent sphere;
    sphere.shape = ECS::ColliderShape::Sphere;
    sphere.radius = 0.5f;
    ECS::Entity ball = addBody(world, "ball", Math::Vec3(0, 2.0f, 0), ECS::BodyType::Dynamic, &sphere);
    simulate(physics, world, 2.0f);
    const ECS::TransformComponent *t = world.getComponent<ECS::TransformComponent>(ball);
    CHECK(t != nullptr);
    CHECK_NEAR(t->position.y, 0.5, 0.08);
    CHECK(std::isfinite(t->position.x) && std::isfinite(t->position.z));
    Physics::RayHit hit;
    CHECK(physics.rayCast(world, Math::Vec3(0, 5, 0), Math::Vec3(0, -1, 0), 10.0f, hit));
    CHECK(hit.entity == ball);
}

TEST(physics, box_stack_settles)
{
    ECS::World world;
    Physics::PhysicsSystem physics;
    CHECK(physics.initialize(&world));
    physics.settings().sleeping = false;
    ECS::ColliderComponent plane;
    plane.shape = ECS::ColliderShape::Plane;
    addBody(world, "ground", Math::Vec3(0, 0, 0), ECS::BodyType::Static, &plane);
    ECS::ColliderComponent box;
    box.shape = ECS::ColliderShape::Box;
    box.half_extents = Math::Vec3(0.5f);
    ECS::Entity bottom = addBody(world, "bottom", Math::Vec3(0, 0.52f, 0), ECS::BodyType::Dynamic, &box);
    ECS::Entity middle = addBody(world, "middle", Math::Vec3(0, 1.54f, 0), ECS::BodyType::Dynamic, &box);
    ECS::Entity top = addBody(world, "top", Math::Vec3(0, 2.56f, 0), ECS::BodyType::Dynamic, &box);
    simulate(physics, world, 2.5f);
    const ECS::TransformComponent *tb = world.getComponent<ECS::TransformComponent>(bottom);
    const ECS::TransformComponent *tt = world.getComponent<ECS::TransformComponent>(top);
    CHECK(tb != nullptr && tt != nullptr);
    CHECK_NEAR(tb->position.y, 0.5, 0.12);
    CHECK(tt->position.y > 2.2f);
    CHECK(physics.contactCount() > 0);
    (void)middle;
}

TEST(physics, hinge_keeps_anchor_distance)
{
    ECS::World world;
    Physics::PhysicsSystem physics;
    CHECK(physics.initialize(&world));
    physics.settings().gravity = Math::Vec3(0.0f);
    physics.settings().sleeping = false;
    ECS::ColliderComponent sphere;
    sphere.shape = ECS::ColliderShape::Sphere;
    sphere.radius = 0.2f;
    ECS::Entity body = addBody(world, "pendulum", Math::Vec3(1, 0, 0), ECS::BodyType::Dynamic, &sphere);
    ECS::HingeJointComponent hinge;
    hinge.anchor = Math::Vec3(0, 0, 0);
    hinge.axis = Math::Vec3(0, 0, 1);
    world.addComponent<ECS::HingeJointComponent>(body, hinge);
    if (ECS::RigidBodyComponent *rb = world.getComponent<ECS::RigidBodyComponent>(body))
        rb->linear_velocity = Math::Vec3(0, 4, 0);
    simulate(physics, world, 1.0f);
    const ECS::TransformComponent *t = world.getComponent<ECS::TransformComponent>(body);
    CHECK(t != nullptr);
    const float distance = Math::length(t->position);
    CHECK(distance > 0.85f && distance < 1.15f);
}

//======================================================================
// Gaussian splats
//======================================================================
TEST(gaussian, loads_3dgs_ply)
{
    Gaussian::GaussianSplatCloud cloud;
    std::string error;
    CHECK(cloud.loadPly(gpu_test::assetPath("splats/genesis_gaussians.ply"), &error));
    CHECK(cloud.count() >= 1000);
    CHECK(cloud.stats().has_sh);
    CHECK(cloud.stats().binary);
    CHECK(cloud.bounds().valid);
    CHECK(cloud.bounds().maxPoint.y > cloud.bounds().minPoint.y);
}

TEST(gaussian, rejects_missing_file)
{
    Gaussian::GaussianSplatCloud cloud;
    std::string error;
    CHECK(!cloud.loadPly(gpu_test::assetPath("splats/does_not_exist.ply"), &error));
    CHECK(!error.empty());
}

TEST(gaussian, loads_splat_format)
{
    // Build a 2-splat antimatter15 .splat file (64 bytes)
    std::vector<uint8_t> buf(64u, 0u);
    auto writeRec = [&](size_t idx, float px, float py, float pz, float sx, float sy, float sz,
                        uint8_t r, uint8_t g, uint8_t b, uint8_t a,
                        uint8_t rw, uint8_t rx, uint8_t ry, uint8_t rz) {
        uint8_t *dst = buf.data() + idx * 32u;
        float vals[6] = {px, py, pz, sx, sy, sz};
        std::memcpy(dst, vals, 24u);
        dst[24] = r; dst[25] = g; dst[26] = b; dst[27] = a;
        dst[28] = rw; dst[29] = rx; dst[30] = ry; dst[31] = rz;
    };
    writeRec(0, 1.25f, -0.5f, 2.0f, 0.1f, 0.2f, 0.3f, 255, 128, 0, 230, 255, 128, 128, 128);
    writeRec(1, -2.0f, 3.0f, 0.5f, 0.4f, 0.1f, 0.2f, 0, 64, 255, 200, 218, 128, 218, 128); // ~90 deg Y rot

    const std::string path = "/tmp/genesis_test_sample.splat";
    CHECK(ResourceIO::writeFile(path, buf.data(), buf.size()));

    Gaussian::GaussianSplatCloud cloud;
    std::string err;
    CHECK(cloud.load(path, &err));
    CHECK(cloud.count() == 2);
    CHECK(cloud.stats().format == "splat");
    CHECK(std::fabs(cloud.splats()[0].position.x - 1.25f) < 1e-5f);
    CHECK(std::fabs(cloud.splats()[0].scale.y - 0.2f) < 1e-5f);
    CHECK(std::fabs(cloud.splats()[0].color.r - 1.0f) < 1e-4f);
    CHECK(std::fabs(cloud.splats()[0].opacity - (230.0f / 255.0f)) < 1e-4f);
    CHECK(std::fabs(cloud.splats()[1].rotation.w - cloud.splats()[1].rotation.y) < 0.02f);
}

TEST(gaussian, loads_spz_v2_and_v3_with_sh)
{
    auto gzipBytes = [](const std::vector<uint8_t> &raw) -> std::vector<uint8_t> {
        std::vector<uint8_t> out;
        z_stream zs{};
        deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
        zs.next_in = const_cast<Bytef *>(reinterpret_cast<const Bytef *>(raw.data()));
        zs.avail_in = (uInt)raw.size();
        uint8_t tmp[4096];
        while (true)
        {
            zs.next_out = tmp;
            zs.avail_out = sizeof(tmp);
            int rc = deflate(&zs, Z_FINISH);
            out.insert(out.end(), tmp, tmp + (sizeof(tmp) - zs.avail_out));
            if (rc == Z_STREAM_END) break;
        }
        deflateEnd(&zs);
        return out;
    };

    auto appendFixed24 = [](std::vector<uint8_t> &v, float val, uint8_t frac_bits) {
        int32_t fx = (int32_t)std::lround(val * (float)(1u << frac_bits));
        v.push_back((uint8_t)(fx & 0xFF));
        v.push_back((uint8_t)((fx >> 8) & 0xFF));
        v.push_back((uint8_t)((fx >> 16) & 0xFF));
    };

    // ---- SPZ v2 (24-bit fixed-point pos, 3-byte quat, SH deg 1, antialiased=1) ----
    {
        std::vector<uint8_t> raw;
        auto pushU32 = [&](uint32_t u) {
            raw.push_back((uint8_t)(u & 0xFF));
            raw.push_back((uint8_t)((u >> 8) & 0xFF));
            raw.push_back((uint8_t)((u >> 16) & 0xFF));
            raw.push_back((uint8_t)((u >> 24) & 0xFF));
        };
        pushU32(0x5053474Eu); // NGSP
        pushU32(2u);          // version 2
        pushU32(1u);          // numPoints = 1
        raw.push_back(1u);    // shDegree = 1 (3 coeffs * 3 ch = 9 bytes)
        raw.push_back(12u);   // fractionalBits = 12
        raw.push_back(0x01u); // flags: antialiased
        raw.push_back(0u);    // reserved

        // positions (9 bytes)
        appendFixed24(raw, 1.5f, 12u);
        appendFixed24(raw, -2.25f, 12u);
        appendFixed24(raw, 0.75f, 12u);
        // alpha (1 byte)
        raw.push_back(204u); // ~0.8
        // color DC (3 bytes): encode f_dc = (+1.0, 0.0, -1.0) with colorScale = 0.15
        auto encCol = [](float f_dc) -> uint8_t {
            return (uint8_t)std::clamp<int>((int)std::lround((f_dc * 0.15f + 0.5f) * 255.0f), 0, 255);
        };
        raw.push_back(encCol(1.0f));
        raw.push_back(encCol(0.0f));
        raw.push_back(encCol(-1.0f));
        // scales (3 bytes): log_scale = (-2.0, -1.0, 0.0) -> (log_s + 10) * 16
        raw.push_back((uint8_t)((-2.0f + 10.0f) * 16.0f));
        raw.push_back((uint8_t)((-1.0f + 10.0f) * 16.0f));
        raw.push_back((uint8_t)((0.0f + 10.0f) * 16.0f));
        // rotation v2 (3 bytes): identity (0, 0, 0) -> (128, 128, 128)
        raw.push_back(128u); raw.push_back(128u); raw.push_back(128u);
        // SH deg 1 (9 bytes interleaved): sh(0)=(0,0,0), sh(1)=(0.5,0,-0.5), sh(2)=(0,0,0)
        uint8_t sh[9] = {128, 128, 128, 192, 128, 64, 128, 128, 128};
        raw.insert(raw.end(), sh, sh + 9);

        std::vector<uint8_t> gz = gzipBytes(raw);
        const std::string path = "/tmp/genesis_test_v2.spz";
        CHECK(ResourceIO::writeFile(path, gz.data(), gz.size()));

        Gaussian::GaussianSplatCloud cloud;
        std::string err;
        CHECK(cloud.load(path, &err));
        CHECK(cloud.count() == 1);
        CHECK(cloud.shDegree() == 1);
        CHECK(cloud.stats().format == "spz_v2");
        CHECK(cloud.stats().antialiased);
        CHECK(std::fabs(cloud.splats()[0].position.x - 1.5f) < 1e-3f);
        CHECK(std::fabs(cloud.splats()[0].position.y - (-2.25f)) < 1e-3f);
        CHECK(std::fabs(cloud.splats()[0].scale.z - 1.0f) < 1e-3f);
        CHECK(std::fabs(cloud.splats()[0].opacity - (204.0f / 255.0f)) < 1e-3f);
        CHECK(std::fabs(cloud.splats()[0].color.g - 0.5f) < 0.02f);
        CHECK(cloud.shRest().size() == 9u);
        CHECK(std::fabs(cloud.shRest()[3] - 0.5f) < 0.02f);
        CHECK(std::fabs(cloud.shRest()[5] - (-0.5f)) < 0.02f);
    }

    // ---- SPZ v3 (smallest-three 32-bit quaternion, SH deg 3) ----
    {
        std::vector<uint8_t> raw;
        auto pushU32 = [&](uint32_t u) {
            raw.push_back((uint8_t)(u & 0xFF));
            raw.push_back((uint8_t)((u >> 8) & 0xFF));
            raw.push_back((uint8_t)((u >> 16) & 0xFF));
            raw.push_back((uint8_t)((u >> 24) & 0xFF));
        };
        pushU32(0x5053474Eu);
        pushU32(3u);  // version 3
        pushU32(1u);  // numPoints = 1
        raw.push_back(3u);  // shDegree = 3 (15 * 3 = 45 bytes)
        raw.push_back(12u); // fractionalBits
        raw.push_back(0u);  // flags
        raw.push_back(0u);

        appendFixed24(raw, -0.5f, 12u);
        appendFixed24(raw, 0.25f, 12u);
        appendFixed24(raw, 3.0f, 12u);
        raw.push_back(255u); // opacity = 1.0
        raw.push_back(128u); raw.push_back(128u); raw.push_back(128u); // mid-grey DC
        raw.push_back(144u); raw.push_back(144u); raw.push_back(144u); // log_scale = -1.0

        // Pack a known non-trivial quaternion q_ref (x, y, z, w) with largest component = x (index 0)
        Math::Quat q_ref = Math::Quat(0.8f, -0.3f, 0.4f, 0.33166248f).normalized();
        float qv[4] = {q_ref.x, q_ref.y, q_ref.z, q_ref.w};
        uint32_t i_largest = 0u;
        for (uint32_t k = 1u; k < 4u; ++k)
            if (std::fabs(qv[k]) > std::fabs(qv[i_largest])) i_largest = k;
        uint32_t neg_l = qv[i_largest] < 0.0f ? 1u : 0u;
        uint32_t comp = i_largest;
        constexpr float kSqrt1_2 = 0.7071067811865475244f;
        for (uint32_t k = 0u; k < 4u; ++k)
        {
            if (k == i_largest) continue;
            uint32_t nb = ((qv[k] < 0.0f) ? 1u : 0u) ^ neg_l;
            uint32_t mag = (uint32_t)std::lround(511.0f * (std::fabs(qv[k]) / kSqrt1_2));
            comp = (comp << 10u) | (nb << 9u) | std::min(mag, 511u);
        }
        pushU32(comp);
        for (size_t k = 0; k < 45u; ++k) raw.push_back(k == 44u ? 192u : 128u);

        std::vector<uint8_t> gz = gzipBytes(raw);
        const std::string path = "/tmp/genesis_test_v3.spz";
        CHECK(ResourceIO::writeFile(path, gz.data(), gz.size()));

        Gaussian::GaussianSplatCloud cloud;
        std::string err;
        CHECK(cloud.load(path, &err));
        CHECK(cloud.count() == 1);
        CHECK(cloud.shDegree() == 3);
        CHECK(cloud.stats().format == "spz_v3");
        const Math::Quat q_dec = cloud.splats()[0].rotation;
        const float qdot = std::fabs(q_dec.x * q_ref.x + q_dec.y * q_ref.y + q_dec.z * q_ref.z + q_dec.w * q_ref.w);
        CHECK(qdot > 0.999f);
        CHECK(cloud.shRest().size() == 45u);
        CHECK(std::fabs(cloud.shRest()[44] - 0.5f) < 0.02f);
    }
}

TEST(gaussian, loads_supersplat_compressed_ply_and_big_endian_ply)
{
    // ---- 1. PlayCanvas SuperSplat compressed PLY (chunk + vertex + sh) ----
    {
        const std::string hdr =
            "ply\n"
            "format binary_little_endian 1.0\n"
            "element chunk 1\n"
            "property float min_x\nproperty float min_y\nproperty float min_z\n"
            "property float max_x\nproperty float max_y\nproperty float max_z\n"
            "property float min_scale_x\nproperty float min_scale_y\nproperty float min_scale_z\n"
            "property float max_scale_x\nproperty float max_scale_y\nproperty float max_scale_z\n"
            "property float min_r\nproperty float min_g\nproperty float min_b\n"
            "property float max_r\nproperty float max_g\nproperty float max_b\n"
            "element vertex 1\n"
            "property uint packed_position\n"
            "property uint packed_rotation\n"
            "property uint packed_scale\n"
            "property uint packed_color\n"
            "element sh 1\n"
            "property uchar f_rest_0\nproperty uchar f_rest_1\nproperty uchar f_rest_2\n"
            "property uchar f_rest_3\nproperty uchar f_rest_4\nproperty uchar f_rest_5\n"
            "property uchar f_rest_6\nproperty uchar f_rest_7\nproperty uchar f_rest_8\n"
            "end_header\n";

        std::vector<uint8_t> bytes(hdr.begin(), hdr.end());
        auto pushF = [&](float v) {
            uint8_t b[4]; std::memcpy(b, &v, 4);
            bytes.insert(bytes.end(), b, b + 4);
        };
        auto pushU = [&](uint32_t v) {
            uint8_t b[4]; std::memcpy(b, &v, 4);
            bytes.insert(bytes.end(), b, b + 4);
        };

        // chunk bounds: pos [-2..2], log_scale [-3..-1], rgb [0..1]
        float chunk18[18] = {
            -2.0f, -2.0f, -2.0f,  2.0f,  2.0f,  2.0f,
            -3.0f, -3.0f, -3.0f, -1.0f, -1.0f, -1.0f,
             0.0f,  0.0f,  0.0f,  1.0f,  1.0f,  1.0f
        };
        for (float f : chunk18) pushF(f);

        // vertex: pos = (2047, 0, 1024) -> (+2, -2, ~0)
        uint32_t ppos = (2047u << 21u) | (0u << 11u) | 1024u;
        // rotation: which=0 (w largest), a=b=c=0.5 unorm => (0,0,0,1)
        uint32_t prot = (0u << 30u) | (512u << 20u) | (512u << 10u) | 512u;
        // scale: max on all axes -> log_scale = -1.0 -> exp(-1.0)
        uint32_t pscl = (2047u << 21u) | (1023u << 11u) | 2047u;
        // color: R=255, G=0, B=128, A=230
        uint32_t pcol = (255u << 24u) | (0u << 16u) | (128u << 8u) | 230u;
        pushU(ppos); pushU(prot); pushU(pscl); pushU(pcol);

        // SH deg 1 planar R(3), G(3), B(3): set R[0] = 255 -> +4.0, others 128 -> ~0
        uint8_t sh9[9] = {255, 128, 128, 128, 128, 128, 128, 128, 0};
        bytes.insert(bytes.end(), sh9, sh9 + 9);

        const std::string path = "/tmp/genesis_test_compressed.ply";
        CHECK(ResourceIO::writeFile(path, bytes.data(), bytes.size()));

        Gaussian::GaussianSplatCloud cloud;
        std::string err;
        CHECK(cloud.load(path, &err));
        CHECK(cloud.count() == 1);
        CHECK(cloud.shDegree() == 1);
        CHECK(cloud.stats().format == "compressed_ply");
        CHECK(std::fabs(cloud.splats()[0].position.x - 2.0f) < 1e-3f);
        CHECK(std::fabs(cloud.splats()[0].position.y - (-2.0f)) < 1e-3f);
        CHECK(std::fabs(cloud.splats()[0].scale.x - std::exp(-1.0f)) < 1e-3f);
        CHECK(std::fabs(cloud.splats()[0].color.r - 1.0f) < 1e-3f);
        CHECK(std::fabs(cloud.splats()[0].opacity - (230.0f / 255.0f)) < 1e-3f);
        CHECK(cloud.splats()[0].rotation.w > 0.99f);
        CHECK(cloud.shRest().size() == 9u);
        CHECK(std::fabs(cloud.shRest()[0] - 4.0f) < 0.05f);   // R[0]
        CHECK(std::fabs(cloud.shRest()[8] - (-4.0f)) < 0.05f); // B[2]
    }

    // ---- 2. binary_big_endian standard 3DGS PLY ----
    {
        const std::string hdr =
            "ply\n"
            "format binary_big_endian 1.0\n"
            "element vertex 1\n"
            "property float x\nproperty float y\nproperty float z\n"
            "property float f_dc_0\nproperty float f_dc_1\nproperty float f_dc_2\n"
            "property float opacity\n"
            "property float scale_0\nproperty float scale_1\nproperty float scale_2\n"
            "property float rot_0\nproperty float rot_1\nproperty float rot_2\nproperty float rot_3\n"
            "end_header\n";
        std::vector<uint8_t> bytes(hdr.begin(), hdr.end());
        auto pushFBE = [&](float v) {
            uint8_t b[4]; std::memcpy(b, &v, 4);
            bytes.push_back(b[3]); bytes.push_back(b[2]); bytes.push_back(b[1]); bytes.push_back(b[0]);
        };
        float rec[14] = {1.0f, 2.0f, -3.0f, 0.0f, 0.0f, 0.0f, 2.0f, -1.0f, -2.0f, -3.0f, 1.0f, 0.0f, 0.0f, 0.0f};
        for (float f : rec) pushFBE(f);

        const std::string path = "/tmp/genesis_test_be.ply";
        CHECK(ResourceIO::writeFile(path, bytes.data(), bytes.size()));

        Gaussian::GaussianSplatCloud cloud;
        std::string err;
        CHECK(cloud.load(path, &err));
        CHECK(cloud.count() == 1);
        CHECK(cloud.stats().format == "binary_big_endian");
        CHECK(std::fabs(cloud.splats()[0].position.x - 1.0f) < 1e-5f);
        CHECK(std::fabs(cloud.splats()[0].position.z - (-3.0f)) < 1e-5f);
        CHECK(std::fabs(cloud.splats()[0].scale.x - std::exp(-1.0f)) < 1e-5f);
    }
}

TEST(gaussian, rotated_sh_matches_local_frame)
{
    // Build a single SH degree-1 splat at the origin with a strong +X/-X directional lobe.
    Gaussian::Splat s;
    s.position = Math::Vec3(0.0f, 0.0f, 0.0f);
    s.scale = Math::Vec3(0.15f, 0.15f, 0.15f);
    s.rotation = Math::Quat::identity();
    s.color = Math::Color(0.5f, 0.5f, 0.5f, 1.0f);
    s.opacity = 0.95f;

    // 3 SH rest coefficients (l=1: m=-1, 0, +1 -> Y, Z, X), interleaved RGB.
    // Put a strong coefficient on sh(2) (X direction) in R and -R in B.
    std::vector<float> sh_rest = {
        0.0f, 0.0f, 0.0f,  // sh(0) (-Y)
        0.0f, 0.0f, 0.0f,  // sh(1) (+Z)
       -0.8f, 0.0f, 0.8f,  // sh(2) (-X): along +X => R increases, B decreases
    };
    Gaussian::GaussianSplatCloud cloud;
    CHECK(cloud.setSplats({s}, 1, sh_rest));
    CHECK(cloud.shDegree() == 1);

    auto makeCam = [](const Math::Vec3 &eye, const Math::Vec3 &target) {
        Render::CameraState cam;
        cam.fov_degrees = 45.0f;
        cam.near_plane = 0.05f;
        cam.far_plane = 100.0f;
        cam.aspect = 1.0f;
        cam.depth_zero_to_one = true;
        cam.lookAt(eye, target, Math::Vec3(0, 1, 0));
        cam.update();
        return cam;
    };

    Gaussian::GaussianSplatRenderer renderer;
    Gaussian::SplatSettings base = Gaussian::SplatSettings::gsplatExact();
    std::vector<Gaussian::GaussianQuadVertex> v_unrot, v_rot_both, v_rot_cloud_only;

    // Case 1: unrotated cloud, camera on -X looking toward +X (vdir_local = +X).
    Render::CameraState cam_neg_x = makeCam(Math::Vec3(-3.0f, 0.0f, 0.0f), Math::Vec3(0, 0, 0));
    CHECK(renderer.projectAndSort(cam_neg_x, 256.0f, 256.0f, cloud, base, v_unrot) == 1);

    // Case 2: rotate BOTH cloud and camera by +90 deg around Y.
    // Relative geometry in cloud local space is identical => SH color MUST match exactly.
    Math::Mat4 rot_y90 = Math::Mat4::fromQuat(Math::Quat::fromAxisAngle(Math::Vec3(0, 1, 0), Math::toRadians(90.0f)));
    Math::Vec3 eye_rot = rot_y90.transformPoint(Math::Vec3(-3.0f, 0.0f, 0.0f));
    Render::CameraState cam_rot = makeCam(eye_rot, Math::Vec3(0, 0, 0));
    Gaussian::SplatSettings rot_set = base;
    rot_set.model_matrix = rot_y90;
    CHECK(renderer.projectAndSort(cam_rot, 256.0f, 256.0f, cloud, rot_set, v_rot_both) == 1);

    // Case 3: keep camera on -X while rotating ONLY the cloud by +90 deg around Y => SH color MUST change.
    CHECK(renderer.projectAndSort(cam_neg_x, 256.0f, 256.0f, cloud, rot_set, v_rot_cloud_only) == 1);

    if (!v_unrot.empty() && !v_rot_both.empty() && !v_rot_cloud_only.empty())
    {
        CHECK(std::fabs(v_unrot[0].color[0] - v_rot_both[0].color[0]) < 1e-4f);
        CHECK(std::fabs(v_unrot[0].color[2] - v_rot_both[0].color[2]) < 1e-4f);
        CHECK(std::fabs(v_unrot[0].color[0] - v_rot_cloud_only[0].color[0]) > 0.25f);
    }
}

TEST(gaussian, multi_cloud_global_depth_sort)
{
    auto makeSplat = [](float z, float r, float g, float b) {
        Gaussian::Splat s;
        s.position = Math::Vec3(0.0f, 0.0f, z);
        s.scale = Math::Vec3(0.25f);
        s.rotation = Math::Quat::identity();
        s.color = Math::Color(r, g, b, 1.0f);
        s.opacity = 0.9f;
        return s;
    };

    // Cloud A has depths 1 and 3 from camera at (0,0,5); Cloud B has depths 2 and 4.
    Gaussian::GaussianSplatCloud cloud_a, cloud_b;
    CHECK(cloud_a.setSplats({makeSplat(4.0f, 1.0f, 0.0f, 0.0f),   // depth 1 (nearest, red)
                             makeSplat(2.0f, 0.0f, 1.0f, 0.0f)})); // depth 3 (green)
    CHECK(cloud_b.setSplats({makeSplat(3.0f, 0.0f, 0.0f, 1.0f),   // depth 2 (blue)
                             makeSplat(1.0f, 1.0f, 1.0f, 0.0f)})); // depth 4 (farthest, yellow)

    Render::CameraState cam;
    cam.fov_degrees = 45.0f;
    cam.near_plane = 0.05f;
    cam.far_plane = 100.0f;
    cam.aspect = 1.0f;
    cam.depth_zero_to_one = true;
    cam.lookAt(Math::Vec3(0, 0, 5), Math::Vec3(0, 0, 0), Math::Vec3(0, 1, 0));
    cam.update();

    Gaussian::CloudBatchEntry batch[2] = {
        {&cloud_a, Gaussian::SplatSettings::gsplatExact()},
        {&cloud_b, Gaussian::SplatSettings::gsplatExact()},
    };
    Gaussian::GaussianSplatRenderer renderer;
    std::vector<Gaussian::GaussianQuadVertex> verts;
    CHECK(renderer.projectAndSortBatch(cam, 256.0f, 256.0f, batch, 2u, verts, true) == 4);
    CHECK(verts.size() == 16);

    // Expected far-to-near order: yellow (d=4) -> green (d=3) -> blue (d=2) -> red (d=1).
    CHECK(verts[0 * 4].color[0] > 0.9f && verts[0 * 4].color[1] > 0.9f && verts[0 * 4].color[2] < 0.1f);
    CHECK(verts[1 * 4].color[0] < 0.1f && verts[1 * 4].color[1] > 0.9f && verts[1 * 4].color[2] < 0.1f);
    CHECK(verts[2 * 4].color[0] < 0.1f && verts[2 * 4].color[1] < 0.1f && verts[2 * 4].color[2] > 0.9f);
    CHECK(verts[3 * 4].color[0] > 0.9f && verts[3 * 4].color[1] < 0.1f && verts[3 * 4].color[2] < 0.1f);
}

//======================================================================
// GPU: JavaScript through RTTI
//======================================================================
TEST_GPU(js, rtti_scene_construction)
{
    gpu_test::TestEngine te;
    if (!te.init(128, 128, false, true))
    {
        CHECK(false);
        return;
    }
    if (!te.engine.hasJS())
    {
        // V8 is optional; nothing to verify in this build.
        return;
    }
    ECS::World &world = te.engine.world();
    ECS::Entity host = world.createEntity("JSHost");
    world.addComponent<ECS::TransformComponent>(host);
    ECS::ScriptComponent script;
    script.language = ECS::ScriptLanguage::JavaScript;
    script.inline_code =
        "var started = false;\n"
        "function start(id) {\n"
        "  var m = renderer.createMaterial('js_test_material');\n"
        "  m.base_color = color(0.2, 0.8, 0.4, 1.0);\n"
        "  m.metallic = 0.5;\n"
        "  m.roughness = 0.25;\n"
        "  var e = world.create('JSSphere');\n"
        "  e.setMesh(renderer.createMesh('sphere', 1.0, 16), m);\n"
        "  e.Transform.position = vec3(0.0, 1.0, 0.0);\n"
        "  var t = e.add('Text');\n"
        "  t.text = 'from V8';\n"
        "  t.offset = vec3(0, 0.8, 0);\n"
        "  var rt = RenderTexture.new('js_rt', 32, 32, true, true);\n"
        "  var cb = CommandBuffer.new('js_overlay');\n"
        "  cb.drawRect(4, 4, 40, 20, color(1, 0, 0, 0.5));\n"
        "  renderer.addCommandBuffer('overlay', cb);\n"
        "  var info = reflect.describe('Material');\n"
        "  genesis.cmd_fill2d(2, 2, 8, 8, 0, 1, 0, 0.5);\n"
        "  var mats = genesis.material_count();\n"
        "  settings.exposure = 1.4;\n"
        "  started = info && info.properties.length > 0;\n"
        "}\n"
        "function tick(dt, id) {\n"
        "  var e = world.find('JSSphere');\n"
        "  if (e) e.Transform.position = vec3(0.0, 1.0 + Math.sin(elapsed()), 0.0);\n"
        "}\n";
    world.addComponent<ECS::ScriptComponent>(host, script);

    for (int i = 0; i < 3; ++i) te.engine.tick();
    CHECK(te.engine.js().errorCount() == 0);
    CHECK(te.engine.js().loadedScripts() == 1);
    CHECK(world.findEntity("JSSphere").valid());
    CHECK(te.engine.render().scene().findMaterial("js_test_material") != nullptr);
    CHECK_NEAR(te.engine.render().settings().exposure, 1.4, 1e-4);

    // Nothing crashed while executing the RTTI tick.
    CHECK(te.engine.js().lastTickMs() >= 0.0);
}

//======================================================================
// CPU: in-process MediaPlayer (libavformat/libavcodec + SDL audio)
//======================================================================
TEST(codec, media_player_decodes_video_and_audio)
{
    API::EncoderDecoderAPI codec;
    CHECK(codec.initialize());
    if (!codec.available()) return; // no FFmpeg build
    auto player = codec.createPlayer();
    CHECK(player != nullptr);
    if (!player) return;
    std::string error;
    // enable_audio=false keeps the test headless; the audio decoder still runs
    // and its PCM is queued for inspection.
    CHECK_MSG(player->open(gpu_test::assetPath("media/sample.mp4"), false, &error), error);
    CHECK(player->isOpen());
    const Media::MediaInfo &info = player->info();
    CHECK(info.has_video);
    CHECK(info.has_audio);
    CHECK_EQ(info.width, 320);
    CHECK_EQ(info.height, 180);
    CHECK(info.video_codec == "h264");
    CHECK(info.audio_codec == "aac");
    CHECK(info.duration > 2.0);

    player->play();
    uint64_t serial = player->videoSerial();
    for (int i = 0; i < 30; ++i) player->update(1.0f / 30.0f);
    CHECK(player->videoPixels() != nullptr);
    CHECK(player->videoSerial() != serial);
    CHECK(player->videoWidth() == 320 && player->videoHeight() == 180);
    CHECK(player->queuedAudioSamples() > 1000);

    CHECK(player->seek(1.0));
    for (int i = 0; i < 5; ++i) player->update(1.0f / 30.0f);
    CHECK(player->position() >= 1.0);

    std::vector<std::vector<uint8_t>> frames;
    int width = 0, height = 0;
    CHECK(player->decodeAllVideo(frames, width, height));
    CHECK(!frames.empty());
    CHECK(width == 320 && height == 180);
    player->close();
}

//======================================================================
// GPU: Compute API (storage buffers, dispatch, readback)
//======================================================================
TEST_GPU(compute, vertex_animation_kernel)
{
    gpu_test::TestEngine te;
    if (!te.init(64, 64, false, false)) { CHECK(false); return; }
    if (!te.engine.compute().supportsHardwareCompute()) return; // e.g. macOS GL 4.1

    API::ComputeAPI &compute = te.engine.compute();
    float input[22] = {0.0f};
    input[5] = 1.0f; // normal z
    float params[8] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f}; // time, amp, freq, speed, count

    API::ComputeAPI::Buffer base = compute.createBuffer(sizeof(input),
                                                        (uint32_t)RHI::BufferUsageFlagBits::Vertex,
                                                        RHI::MemoryUsage::CpuToGpu, input, sizeof(input));
    API::ComputeAPI::Buffer out = compute.createBuffer(sizeof(input),
                                                       (uint32_t)RHI::BufferUsageFlagBits::Vertex |
                                                           (uint32_t)RHI::BufferUsageFlagBits::TransferSrc,
                                                       RHI::MemoryUsage::GpuToCpu);
    API::ComputeAPI::Buffer uniforms = compute.createBuffer(sizeof(params),
                                                            (uint32_t)RHI::BufferUsageFlagBits::Uniform,
                                                            RHI::MemoryUsage::CpuToGpu, params, sizeof(params));
    CHECK(base.valid() && out.valid() && uniforms.valid());

    API::ComputeAPI::KernelDesc desc;
    desc.shader = "anim/vertex_anim.comp";
    desc.workgroup_x = 64;
    desc.bindings = {{0, "BaseVertexBuffer", true}, {1, "AnimatedVertexBuffer", false}, {2, "AnimParams", false}};
    std::string error;
    auto kernel = compute.createKernel(desc, &error);
    CHECK_MSG(kernel != nullptr, error);
    if (!kernel) return;
    std::vector<API::ComputeAPI::Buffer *> buffers = {&base, &out, &uniforms};
    CHECK_MSG(compute.bind(*kernel, buffers, &error), error);
    CHECK(compute.execute(*kernel, 1, 1, 1, &out, RHI::BufferAccess::HostRead));

    float result[22] = {0.0f};
    CHECK(compute.read(out, result, sizeof(result)));
    // wave = sin(0*1 + 1) * cos(0*0.7 + 0.6) = sin(1)*cos(0.6)
    CHECK_NEAR(result[1], std::sin(1.0f) * std::cos(0.6f), 0.01);
    CHECK(std::fabs(result[0]) > 0.01f); // secondary x ripple

    compute.destroyBuffer(base);
    compute.destroyBuffer(out);
    compute.destroyBuffer(uniforms);
}

//======================================================================
// GPU: animation components (2D sprite + 3D compute vertex animation)
//======================================================================
TEST_GPU(animation, sprite_and_vertex_animation_scene)
{
    gpu_test::TestEngine te;
    if (!te.init(192, 128, false, false)) { CHECK(false); return; }
    te.addCamera(Math::Vec3(0, 3, 7), Math::Vec3(0, 0, 0), 50.0f);
    te.engine.render().settings().show_skybox = false;
    te.engine.render().settings().use_ibl = false;

    MaterialData mat;
    mat.name = "anim_material";
    mat.base_color_factor = Math::Color(0.3f, 0.8f, 1.0f, 1.0f);
    auto model = Procedural::wrapMesh(Procedural::makePlane(6.0f, 6.0f, 24), mat, "anim_plane");
    te.addMesh(model, Math::Vec3(0, 0, 0), 1.0f, "AnimPlane");
    ECS::Entity plane = te.engine.world().findEntity("AnimPlane");
    CHECK(plane.valid());
    if (plane.valid())
    {
        ECS::VertexAnimationComponent anim;
        anim.amplitude = 0.35f;
        anim.frequency = 1.8f;
        anim.speed = 1.4f;
        te.engine.world().addComponent<ECS::VertexAnimationComponent>(plane, anim);
    }

    ECS::Entity sprite = te.engine.world().createEntity("Sprite");
    te.engine.world().addComponent<ECS::TransformComponent>(sprite);
    ECS::SpriteAnimationComponent sa;
    sa.texture = gpu_test::assetPath("textures/sprite_sheet.png");
    sa.columns = 4;
    sa.rows = 2;
    sa.frame_count = 8;
    sa.fps = 16.0f;
    sa.size = 96.0f;
    sa.screen_position = Math::Vec3(20.0f, 20.0f, 0.0f);
    te.engine.world().addComponent<ECS::SpriteAnimationComponent>(sprite, sa);

    for (int i = 0; i < 6; ++i) te.engine.tick();
    CHECK(te.engine.animation().sprites() == 1);
    if (te.engine.compute().supportsHardwareCompute())
    {
        CHECK(te.engine.animation().vertex_animations() >= 1);
        CHECK(te.engine.animation().dispatches() > 0);
    }
    gpu_test::Image image;
    CHECK(te.capture(image));
    CHECK(image.valid());
    CHECK(image.averageLuminance() > 0.01f);
}

//======================================================================
// GPU: Ray Tracing API (compute path on GL/Vulkan/Metal)
//======================================================================
TEST_GPU(raytracing, gpu_trace_to_texture)
{
    gpu_test::TestEngine te;
    if (!te.init(96, 64, false, false)) { CHECK(false); return; }
    API::RayTracingAPI &rt = te.engine.rayTracing();
    CHECK(rt.available());
    std::vector<API::RTSphere> spheres;
    for (int i = 0; i < 6; ++i)
    {
        API::RTSphere s;
        const float a = (float)i * 1.05f;
        s.center = Math::Vec3(std::cos(a) * 2.2f, 0.8f + (float)(i % 2) * 0.5f, std::sin(a) * 2.2f - 1.0f);
        s.radius = 0.55f;
        s.color = Math::Color(0.2f + 0.12f * i, 0.8f - 0.08f * i, 0.35f + 0.1f * i, 1.0f);
        s.metallic = (i % 3 == 0) ? 1.0f : 0.0f;
        spheres.push_back(s);
    }
    rt.setScene(spheres);
    API::RTCamera camera;
    camera.eye = Math::Vec3(0.0f, 2.2f, 6.5f);
    camera.forward = Math::normalize(Math::Vec3(0.0f, 0.1f, 0.0f) - camera.eye);
    camera.right = Math::normalize(Math::cross(camera.forward, Math::Vec3(0, 1, 0)));
    camera.up = Math::cross(camera.right, camera.forward);
    camera.aspect = 96.0f / 64.0f;
    API::RTSettings settings;
    settings.width = 96;
    settings.height = 64;
    settings.samples = 1;
    CHECK(rt.trace(camera, settings));
    CHECK(rt.outputTexture() != nullptr);
    if (rt.stats().gpu)
    {
        CHECK(rt.stats().zero_copy_output);
        CHECK(rt.stats().cpu_readback_bytes == 0);
    }
    CHECK(rt.capturePixels());
    CHECK(rt.stats().cpu_readback_bytes == (size_t)96 * 64 * 4);
    CHECK(rt.pixels().size() == (size_t)96 * 64 * 4);
    size_t non_black = 0;
    for (size_t i = 0; i + 3 < rt.pixels().size(); i += 4)
        if (rt.pixels()[i] + rt.pixels()[i + 1] + rt.pixels()[i + 2] > 30) ++non_black;
    CHECK(non_black > 200);
    const size_t top_sky = ((size_t)2 * 96 + 48) * 4;
    CHECK(rt.pixels()[top_sky + 2] > rt.pixels()[top_sky]);
    if (te.engine.compute().supportsHardwareCompute())
    {
        CHECK(rt.stats().gpu);
        CHECK(rt.backendName().find("CPU") == std::string::npos);
    }
    settings.width = 48;
    settings.height = 32;
    CHECK(rt.trace(camera, settings));
    CHECK(rt.outputTexture() != nullptr);
    CHECK(rt.capturePixels());
    CHECK(rt.pixels().size() == (size_t)48 * 32 * 4);
}

//======================================================================
// GPU: four public API facades coexist and the old render path still works
//======================================================================
TEST_GPU(api, four_facades)
{
    gpu_test::TestEngine te;
    if (!te.init(64, 64, false, false)) { CHECK(false); return; }
    CHECK(te.engine.rendering().valid());
    CHECK(std::string(te.engine.rendering().backendName()) == RHI::backendTypeName(gpu_test::g_backend));
    CHECK(te.engine.rendering().renderer() == &te.engine.render());
    CHECK(te.engine.compute().available());
    CHECK(te.engine.rayTracing().available());
    CHECK(!te.engine.encoderDecoder().codecs().empty());
    CHECK(te.engine.encoderDecoder().codecs()[0].name == "raw");

    // Existing rendering still produces a valid frame through the same path.
    te.addCamera(Math::Vec3(0, 0, 4), Math::Vec3(0.0f));
    gpu_test::Image image;
    CHECK(te.capture(image));
    CHECK(image.valid());
}

//======================================================================
// CPU: Encoder & Decoder API (raw / PNG / H.264 if ffmpeg exists)
//======================================================================
TEST(codec, raw_and_png_roundtrip)
{
    API::EncoderDecoderAPI codec;
    CHECK(codec.initialize());
    std::vector<API::FrameImage> frames;
    for (int f = 0; f < 3; ++f)
    {
        API::FrameImage frame;
        frame.width = 32;
        frame.height = 24;
        frame.rgba.resize((size_t)frame.width * frame.height * 4);
        for (uint32_t y = 0; y < frame.height; ++y)
            for (uint32_t x = 0; x < frame.width; ++x)
            {
                const size_t i = ((size_t)y * frame.width + x) * 4;
                frame.rgba[i + 0] = (uint8_t)(x * 8 + f * 20);
                frame.rgba[i + 1] = (uint8_t)(y * 10);
                frame.rgba[i + 2] = (uint8_t)(f * 80);
                frame.rgba[i + 3] = 255;
            }
        frames.push_back(std::move(frame));
    }

    API::CodecOptions raw_options;
    raw_options.codec = API::Codec::Raw;
    CHECK(codec.encodeSequence(frames, "/tmp/genesis_codec_test.gseq", raw_options));
    std::vector<API::FrameImage> decoded;
    CHECK(codec.decodeSequence("/tmp/genesis_codec_test.gseq", decoded));
    CHECK(decoded.size() == frames.size());
    if (decoded.size() == frames.size())
        CHECK(decoded[1].rgba == frames[1].rgba);

    std::vector<uint8_t> png;
    std::string error;
    CHECK(codec.encodeFrame(frames[0], png, API::Codec::PNG, &error));
    API::FrameImage png_frame;
    CHECK(codec.decodeFrame(png.data(), png.size(), png_frame, &error));
    CHECK(png_frame.width == frames[0].width && png_frame.height == frames[0].height);
    CHECK(png_frame.rgba == frames[0].rgba);
}

TEST(codec, h264_hardware_or_software_roundtrip)
{
    API::EncoderDecoderAPI codec;
    CHECK(codec.initialize());
    if (!codec.available()) return; // ffmpeg is optional
    std::vector<API::FrameImage> frames;
    for (int f = 0; f < 5; ++f)
    {
        API::FrameImage frame;
        frame.width = 64;
        frame.height = 48;
        frame.rgba.resize((size_t)frame.width * frame.height * 4);
        for (size_t i = 0; i < frame.rgba.size(); i += 4)
        {
            const size_t p = i / 4;
            frame.rgba[i + 0] = (uint8_t)((p % frame.width) * 3 + f * 10);
            frame.rgba[i + 1] = (uint8_t)((p / frame.width) * 4);
            frame.rgba[i + 2] = (uint8_t)(f * 40);
            frame.rgba[i + 3] = 255;
        }
        frames.push_back(std::move(frame));
    }
    API::CodecOptions options;
    options.codec = API::Codec::H264;
    options.fps = 10;
    options.prefer_hardware = true;
    std::string error;
    if (!codec.encodeSequence(frames, "/tmp/genesis_codec_test.mp4", options, &error))
    {
        CHECK_MSG(false, error);
        return;
    }
    std::vector<API::FrameImage> decoded;
    CHECK(codec.decodeSequence("/tmp/genesis_codec_test.mp4", decoded, &error));
    CHECK(decoded.size() >= 4);
    if (!decoded.empty())
    {
        CHECK(decoded[0].width == 64 && decoded[0].height == 48);
        CHECK(!codec.lastBackend().empty());
    }
}

//======================================================================
// GPU: gaussian splats render through the shared batch path
//======================================================================
TEST_GPU(gaussian, splats_render_on_every_backend)
{
    gpu_test::TestEngine te;
    if (!te.init(192, 144, false, false))
    {
        CHECK(false);
        return;
    }
    te.addCamera(Math::Vec3(0, 2.0f, 6.0f), Math::Vec3(0, 1.8f, 0), 45.0f);
    te.engine.render().settings().show_skybox = false;
    te.engine.render().settings().use_ibl = false;
    te.engine.render().settings().ambient_intensity = 0.0f;
    te.engine.tick(); // sync the camera

    Gaussian::GaussianSplatCloud cloud;
    std::string error;
    CHECK(cloud.loadPly(gpu_test::assetPath("splats/genesis_gaussians.ply"), &error));
    if (!cloud.loaded()) return;

    Gaussian::GaussianSplatRenderer splats;
    Gaussian::SplatSettings settings;
    settings.size_scale = 1.0f;
    settings.opacity_scale = 0.6f;
    settings.max_splats = 4000;
    auto cb = std::make_shared<Render::CommandBuffer>("test_splats");
    splats.record(te.engine.render(), *cb, cloud, settings);
    CHECK(cb->size() > 1000);
    te.engine.render().addCommandBuffer(Render::CameraEvent::Overlay, cb);

    gpu_test::Image image;
    CHECK(te.capture(image));
    CHECK(image.valid());
    CHECK(image.countAbove(0.03f) > (size_t)image.width * image.height / 20);
    CHECK(image.averageLuminance() > 0.005f);
}

TEST_GPU(gaussian, ecs_component_scene_roundtrip_and_multi_cloud_render)
{
    gpu_test::TestEngine te;
    if (!te.init(192, 144, false, false))
    {
        CHECK(false);
        return;
    }
    te.addCamera(Math::Vec3(0, 2.0f, 6.0f), Math::Vec3(0, 1.8f, 0), 45.0f);
    te.engine.render().settings().show_skybox = false;
    te.engine.render().settings().use_ibl = false;
    te.engine.render().settings().ambient_intensity = 0.0f;

    // 1. Reflection & ECS component creation
    CHECK(Reflect::findComponent("GaussianSplat") != nullptr);
    ECS::Entity e = te.engine.world().createEntity("SplatActor");
    te.engine.world().addComponent<ECS::TransformComponent>(e);
    ECS::GaussianSplatComponent gs;
    gs.source_path = "splats/genesis_gaussians.ply";
    gs.size_scale = 1.15f;
    gs.opacity_scale = 0.9f;
    gs.evaluate_sh = true;
    gs.depth_test = true;
    gs.srgb_to_linear = true;
    te.engine.world().addComponent<ECS::GaussianSplatComponent>(e, gs);

    // 2. Round-trip through .scene.json
    const std::string asset_dir = te.engine.config().asset_dir;
    const std::string saved = Scene::saveToText(te.engine, asset_dir, "SplatRoundtrip");
    CHECK(saved.find("\"gaussian_splat\"") != std::string::npos);

    te.engine.world().clear();
    const Scene::LoadResult loaded = Scene::loadFromText(te.engine, saved, asset_dir, "SplatRoundtrip");
    CHECK(loaded.ok);
    ECS::Entity reloaded = te.engine.world().findEntity("SplatActor");
    CHECK(reloaded.valid());
    auto *rgs = te.engine.world().getComponent<ECS::GaussianSplatComponent>(reloaded);
    CHECK(rgs != nullptr);
    if (rgs)
    {
        CHECK(std::fabs(rgs->size_scale - 1.15f) < 1e-3f);
        CHECK(std::fabs(rgs->opacity_scale - 0.9f) < 1e-3f);
        CHECK(rgs->depth_test);
        CHECK(rgs->srgb_to_linear);
    }

    // 3. Render ECS GaussianSplatComponent via EWA pass
    te.engine.tick();
    gpu_test::Image ecs_img;
    CHECK(te.capture(ecs_img));
    CHECK(ecs_img.valid());
    CHECK(te.engine.render().lastGaussianStats().drawn >= 1000);
    CHECK(ecs_img.countAbove(0.03f) > (size_t)ecs_img.width * ecs_img.height / 20);

    // 4. Verify GPU cross-cloud global depth sort: submit FAR blue cloud AFTER NEAR red cloud;
    //    near red cloud must still composite ON TOP at the image center!
    if (rgs) rgs->visible = false;
    te.engine.render().settings().tonemap_mode = Render::TonemapMode::None;
    te.engine.render().settings().exposure = 1.0f;
    te.engine.render().settings().gamma = 1.0f;
    te.engine.render().settings().clear_color = Math::Color(0, 0, 0, 1);

    Gaussian::Splat near_red, far_blue;
    near_red.position = Math::Vec3(0.0f, 1.8f, 1.5f); // closer to camera at (0, 2, 6)
    near_red.scale = Math::Vec3(0.6f);
    near_red.color = Math::Color(1.0f, 0.0f, 0.0f, 1.0f);
    near_red.opacity = 0.98f;

    far_blue.position = Math::Vec3(0.0f, 1.8f, -0.5f); // farther from camera
    far_blue.scale = Math::Vec3(0.8f);
    far_blue.color = Math::Color(0.0f, 0.0f, 1.0f, 1.0f);
    far_blue.opacity = 0.98f;

    Gaussian::GaussianSplatCloud cloud_red, cloud_blue;
    CHECK(cloud_red.setSplats({near_red}));
    CHECK(cloud_blue.setSplats({far_blue}));

    Gaussian::SplatSettings sset = Gaussian::SplatSettings::gsplatExact();
    sset.depth_test = true;
    te.engine.render().submitGaussianCloud(&cloud_red, sset);
    te.engine.render().submitGaussianCloud(&cloud_blue, sset); // submitted second, but farther!

    gpu_test::Image overlap_img;
    CHECK(te.capture(overlap_img));
    CHECK(overlap_img.valid());
    uint8_t cr = 0, cg = 0, cb = 0, ca = 0;
    overlap_img.at(overlap_img.width / 2, overlap_img.height / 2, cr, cg, cb, ca);
    CHECK(cr > 180);
    CHECK(cb < 50);
}

TEST_GPU(gaussian, gpu_compute_matches_cpu_ewa_and_multi_cloud_sort)
{
    gpu_test::TestEngine te;
    if (!te.init(192, 144, false, false))
    {
        CHECK(false);
        return;
    }
    if (!te.engine.render().supportsGaussianGpuCompute())
    {
        return;
    }
    te.addCamera(Math::Vec3(0, 2.0f, 6.0f), Math::Vec3(0, 1.8f, 0), 45.0f);
    te.engine.render().settings().show_skybox = false;
    te.engine.render().settings().use_ibl = false;
    te.engine.render().settings().ambient_intensity = 0.0f;
    te.engine.render().settings().tonemap_mode = Render::TonemapMode::None;
    te.engine.render().settings().exposure = 1.0f;
    te.engine.render().settings().gamma = 1.0f;
    te.engine.render().settings().clear_color = Math::Color(0, 0, 0, 1);

    // 1. Pixel parity on 12,000-splat PLY (CPU EWA vs GPU Compute EWA)
    Gaussian::GaussianSplatCloud cloud;
    std::string err;
    CHECK(cloud.load(gpu_test::assetPath("splats/genesis_gaussians.ply"), &err));
    if (!cloud.loaded()) return;

    Gaussian::SplatSettings sset = Gaussian::SplatSettings::gsplatExact();
    sset.depth_test = true;

    te.engine.render().settings().gaussian_compute_mode = Render::GaussianComputeMode::Cpu;
    te.engine.render().submitGaussianCloud(&cloud, sset);
    gpu_test::Image img_cpu;
    CHECK(te.capture(img_cpu));
    CHECK(!te.engine.render().lastGaussianStats().used_gpu_compute);

    te.engine.render().settings().gaussian_compute_mode = Render::GaussianComputeMode::Gpu;
    te.engine.render().submitGaussianCloud(&cloud, sset);
    gpu_test::Image img_gpu;
    CHECK(te.capture(img_gpu));
    CHECK(te.engine.render().lastGaussianStats().used_gpu_compute);

    CHECK(img_cpu.valid() && img_gpu.valid());
    double abs_diff_sum = 0.0;
    const size_t n_px = (size_t)img_cpu.width * img_cpu.height;
    for (uint32_t y = 0; y < img_cpu.height; ++y)
    {
        for (uint32_t x = 0; x < img_cpu.width; ++x)
        {
            uint8_t r0, g0, b0, a0, r1, g1, b1, a1;
            img_cpu.at(x, y, r0, g0, b0, a0);
            img_gpu.at(x, y, r1, g1, b1, a1);
            abs_diff_sum += std::abs((int)r0 - (int)r1) + std::abs((int)g0 - (int)g1) + std::abs((int)b0 - (int)b1);
        }
    }
    const double mae = abs_diff_sum / (double)(n_px * 3u);
    CHECK(mae < 1.0);

    // 2. Multi-cloud global GPU Radix Sort: submit FAR blue cloud AFTER NEAR red cloud
    Gaussian::Splat near_red, far_blue;
    near_red.position = Math::Vec3(0.0f, 1.8f, 1.5f);
    near_red.scale = Math::Vec3(0.6f);
    near_red.color = Math::Color(1.0f, 0.0f, 0.0f, 1.0f);
    near_red.opacity = 0.98f;

    far_blue.position = Math::Vec3(0.0f, 1.8f, -0.5f);
    far_blue.scale = Math::Vec3(0.8f);
    far_blue.color = Math::Color(0.0f, 0.0f, 1.0f, 1.0f);
    far_blue.opacity = 0.98f;

    Gaussian::GaussianSplatCloud cloud_red, cloud_blue;
    CHECK(cloud_red.setSplats({near_red}));
    CHECK(cloud_blue.setSplats({far_blue}));

    te.engine.render().submitGaussianCloud(&cloud_red, sset);
    te.engine.render().submitGaussianCloud(&cloud_blue, sset);
    gpu_test::Image gpu_overlap;
    CHECK(te.capture(gpu_overlap));
    CHECK(te.engine.render().lastGaussianStats().used_gpu_compute);
    uint8_t cr = 0, cg = 0, cb = 0, ca = 0;
    gpu_overlap.at(gpu_overlap.width / 2, gpu_overlap.height / 2, cr, cg, cb, ca);
    CHECK(cr > 180);
    CHECK(cb < 50);

    // 3. Multi-level Blelloch scan stress test (20,000 splats -> 79 tiles -> 1,264 hist elems > 512 => 2-level scan!)
    std::vector<Gaussian::Splat> big(20000);
    for (size_t i = 0; i < big.size(); ++i)
    {
        big[i].position = Math::Vec3(0.0f, 1.8f, -10.0f - (float)(i % 100) * 0.01f);
        big[i].scale = Math::Vec3(0.02f);
        big[i].color = Math::Color(0.0f, 1.0f, 0.0f, 1.0f);
        big[i].opacity = 0.5f;
    }
    big[0] = far_blue;     // index 0, farther
    big[19999] = near_red; // index 19999, nearest -> must sort to last and draw ON TOP!
    Gaussian::GaussianSplatCloud big_cloud;
    CHECK(big_cloud.setSplats(std::move(big)));
    te.engine.render().submitGaussianCloud(&big_cloud, sset);
    gpu_test::Image big_img;
    CHECK(te.capture(big_img));
    CHECK(te.engine.render().lastGaussianStats().used_gpu_compute);
    CHECK(te.engine.render().lastGaussianStats().drawn == 20000u);
    big_img.at(big_img.width / 2, big_img.height / 2, cr, cg, cb, ca);
    CHECK(cr > 180);
    CHECK(cb < 50);

    // 4. GPU Compute SH degree-3 + rotated model_matrix parity vs CPU EWA
    {
        Gaussian::Splat sh_sp;
        sh_sp.position = Math::Vec3(0.0f, 0.0f, 0.0f);
        sh_sp.scale = Math::Vec3(0.8f);
        sh_sp.color = Math::Color(0.45f, 0.45f, 0.45f, 1.0f);
        sh_sp.opacity = 0.98f;
        std::vector<float> sh_rest(45u, 0.0f);
        // Populate degree 1 (idx 0..2), degree 2 (idx 3..7), and degree 3 (idx 8..14)
        sh_rest[0 * 3 + 0] =  0.4f; sh_rest[1 * 3 + 1] = -0.3f; sh_rest[2 * 3 + 2] =  0.6f;
        sh_rest[5 * 3 + 0] =  0.35f; sh_rest[7 * 3 + 1] = 0.45f;
        sh_rest[11 * 3 + 0] = -0.3f; sh_rest[14 * 3 + 2] = 0.5f;
        Gaussian::GaussianSplatCloud sh_cloud;
        CHECK(sh_cloud.setSplats({sh_sp}, 3u, sh_rest));

        Gaussian::SplatSettings sh_set = Gaussian::SplatSettings::gsplatExact();
        sh_set.depth_test = true;
        sh_set.evaluate_sh = true;
        sh_set.model_matrix = Math::Mat4::translate(Math::Vec3(0.0f, 1.8f, 0.0f)) *
                              Math::Mat4::fromQuat(Math::Quat::fromAxisAngle(Math::normalize(Math::Vec3(0.3f, 1.0f, -0.2f)),
                                                                             Math::toRadians(55.0f)));

        te.engine.render().settings().gaussian_compute_mode = Render::GaussianComputeMode::Cpu;
        te.engine.render().submitGaussianCloud(&sh_cloud, sh_set);
        gpu_test::Image sh_cpu;
        CHECK(te.capture(sh_cpu));

        te.engine.render().settings().gaussian_compute_mode = Render::GaussianComputeMode::Gpu;
        te.engine.render().submitGaussianCloud(&sh_cloud, sh_set);
        gpu_test::Image sh_gpu;
        CHECK(te.capture(sh_gpu));
        CHECK(te.engine.render().lastGaussianStats().used_gpu_compute);

        uint8_t r0, g0, b0, a0, r1, g1, b1, a1;
        sh_cpu.at(sh_cpu.width / 2, sh_cpu.height / 2, r0, g0, b0, a0);
        sh_gpu.at(sh_gpu.width / 2, sh_gpu.height / 2, r1, g1, b1, a1);
        CHECK(std::abs((int)r0 - (int)r1) <= 2);
        CHECK(std::abs((int)g0 - (int)g1) <= 2);
        CHECK(std::abs((int)b0 - (int)b1) <= 2);
        // Confirm SH actually modulated color away from flat grey
        CHECK(std::abs((int)r1 - (int)b1) > 20 || std::abs((int)r1 - (int)g1) > 20);
    }

    // 5. GPU Compute inside FrameGraph path (`settings().framegraph = true`)
    {
        te.engine.render().settings().framegraph = true;
        te.engine.render().settings().gaussian_compute_mode = Render::GaussianComputeMode::Gpu;
        te.engine.render().submitGaussianCloud(&cloud_red, sset);
        te.engine.render().submitGaussianCloud(&cloud_blue, sset);
        gpu_test::Image fg_img;
        CHECK(te.capture(fg_img));
        CHECK(te.engine.render().lastGaussianStats().used_gpu_compute);
        uint8_t fr = 0, fg = 0, fb = 0, fa = 0;
        fg_img.at(fg_img.width / 2, fg_img.height / 2, fr, fg, fb, fa);
        CHECK(fr > 180);
        CHECK(fb < 50);
    }
}

//======================================================================
// GPU: package -> JSON scene -> JS + physics, end to end
//======================================================================
TEST_GPU(package, cascade_scene_runs_from_package)
{
    gpu_test::TestEngine te;
    if (!te.init(160, 120, false, true))
    {
        CHECK(false);
        return;
    }
    if (!te.engine.hasJS()) return;
    std::string error;
    AssetPackagePtr package = te.engine.loadAssetPackage(gpu_test::assetPath("packages/cascade.gpkg"), &error);
    CHECK(package != nullptr);
    CHECK(te.engine.activePackage() != nullptr);
    const std::string root = te.engine.packageRoot();
    Scene::LoadResult result =
        Scene::loadFromFile(te.engine, ResourceIO::joinPath(root, "scenes/cascade.scene.json"), root);
    CHECK(result.ok);
    CHECK(result.entities >= 15);
    CHECK(result.materials >= 4);
    CHECK(result.scripts >= 1);
    CHECK(result.physics_bodies >= 10);

    for (int i = 0; i < 4; ++i) te.engine.tick();
    CHECK(te.engine.hasJS());
    CHECK(te.engine.js().loadedScripts() >= 1);
    CHECK(te.engine.js().errorCount() == 0);
    CHECK(te.engine.world().findEntity("Target_1").valid());
    CHECK(te.engine.physics().bodyCount() >= 10);

    // Drive the game's own JS entry point and verify the created ball is
    // simulated by the physics system.
    ECS::Entity game_script = te.engine.world().findEntity("GameScript");
    ECS::Entity target_entity = te.engine.world().findEntity("Target_1");
    CHECK(game_script.valid());
    if (game_script.valid())
    {
        CHECK(te.engine.js().executeInScript(game_script, "launch();", "=test"));
        te.engine.tick();
        ECS::Entity ball = ECS::nullEntity();
        for (ECS::Entity e : te.engine.world().entities())
            if (te.engine.world().entityName(e).rfind("Ball_", 0) == 0) ball = e;
        CHECK(ball.valid());
        if (ball.valid())
        {
            const ECS::TransformComponent *before = te.engine.world().getComponent<ECS::TransformComponent>(ball);
            const float start_z = before ? before->position.z : 0.0f;
            Math::Vec3 target_before(0.0f);
            if (const ECS::TransformComponent *t = te.engine.world().getComponent<ECS::TransformComponent>(target_entity))
                target_before = t->position;
            for (int i = 0; i < 120; ++i) te.engine.physics().update(te.engine.world(), 1.0f / 60.0f);
            const ECS::TransformComponent *after = te.engine.world().getComponent<ECS::TransformComponent>(ball);
            CHECK(after != nullptr);
            if (after) CHECK(after->position.z < start_z - 2.0f); // launched towards the crates
            const ECS::TransformComponent *target_after =
                te.engine.world().getComponent<ECS::TransformComponent>(target_entity);
            CHECK(target_after != nullptr);
            if (target_after)
                CHECK(Math::length(target_after->position - target_before) > 0.05f); // the ball hit the stack
        }
        CHECK(te.engine.js().errorCount() == 0);
    }
}
