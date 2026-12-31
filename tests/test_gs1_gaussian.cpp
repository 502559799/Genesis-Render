// GS-1: 3DGS file formats, EWA projection, sort and backend readback.
#include "test_gpu_utils.hpp"
#include "renderer/gaussian_splat.hpp"
#include "renderer/shaders/generated/genesis_shaders_generated.h"

#if GENESIS_RHI_WEBGPU
#include "rhi/webgpu/webgpu_device.hpp"
#endif

#include <chrono>
#include <cstring>
#include <filesystem>
#include <zlib.h>

using namespace Genesis;

namespace
{
    constexpr const char *kGaussianShaders[] = {
        "scene/gaussian_splat.vert", "scene/gaussian_splat.frag",
        "scene/gsplat_project.comp", "scene/gsplat_gather.comp", "scene/gsplat_schedule.comp",
        "scene/gsplat_radix_hist.comp", "scene/gsplat_radix_scan.comp", "scene/gsplat_radix_scatter.comp"
    };

    struct SampleFile
    {
        std::string path;
        explicit SampleFile(const char *name)
            : path((std::filesystem::temp_directory_path() /
                    (std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + name)).string()) {}
        ~SampleFile() { std::error_code ec; std::filesystem::remove(path, ec); }
    };
}

TEST(gaussian, all_shaders_baked)
{
    for (const char *name : kGaussianShaders)
    {
        const auto *b = Shaders::findShader(name);
        CHECK_MSG(b, name);
        if (!b) continue;
        CHECK_MSG(!GENESIS_RHI_OPENGL || (b->glsl && b->glsl_size), name);
        CHECK_MSG(!(GENESIS_RHI_VULKAN || GENESIS_RHI_WEBGPU) || (b->spirv && b->spirv_words), name);
        CHECK_MSG(!GENESIS_RHI_METAL || (b->msl && b->msl_size), name);
        CHECK_MSG(!GENESIS_RHI_WEBGPU || (b->wgsl && b->wgsl_size), name);
    }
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

    SampleFile sample("genesis_test_sample.splat");
    const auto &path = sample.path;
    CHECK(ResourceIO::writeFile(path, buf.data(), buf.size()));

    Gaussian::GaussianSplatCloud cloud;
    std::string err;
    CHECK(cloud.load(path, &err));
    CHECK(cloud.count() == 2);
    if (cloud.count() != 2) return;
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
        SampleFile sample("genesis_test_v2.spz");
        const auto &path = sample.path;
        CHECK(ResourceIO::writeFile(path, gz.data(), gz.size()));

        Gaussian::GaussianSplatCloud cloud;
        std::string err;
        CHECK(cloud.load(path, &err));
        CHECK(cloud.count() == 1);
        if (cloud.count() != 1) return;
        CHECK(cloud.shDegree() == 1);
        CHECK(cloud.stats().format == "spz_v2");
        CHECK(cloud.stats().antialiased);
        CHECK(std::fabs(cloud.splats()[0].position.x - 1.5f) < 1e-3f);
        CHECK(std::fabs(cloud.splats()[0].position.y - (-2.25f)) < 1e-3f);
        CHECK(std::fabs(cloud.splats()[0].scale.z - 1.0f) < 1e-3f);
        CHECK(std::fabs(cloud.splats()[0].opacity - (204.0f / 255.0f)) < 1e-3f);
        CHECK(std::fabs(cloud.splats()[0].color.g - 0.5f) < 0.02f);
        CHECK(cloud.shRest().size() == 9u);
        if (cloud.shRest().size() != 9u) return;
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
        SampleFile sample("genesis_test_v3.spz");
        const auto &path = sample.path;
        CHECK(ResourceIO::writeFile(path, gz.data(), gz.size()));

        Gaussian::GaussianSplatCloud cloud;
        std::string err;
        CHECK(cloud.load(path, &err));
        CHECK(cloud.count() == 1);
        if (cloud.count() != 1) return;
        CHECK(cloud.shDegree() == 3);
        CHECK(cloud.stats().format == "spz_v3");
        const Math::Quat q_dec = cloud.splats()[0].rotation;
        const float qdot = std::fabs(q_dec.x * q_ref.x + q_dec.y * q_ref.y + q_dec.z * q_ref.z + q_dec.w * q_ref.w);
        CHECK(qdot > 0.999f);
        CHECK(cloud.shRest().size() == 45u);
        if (cloud.shRest().size() != 45u) return;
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

        SampleFile sample("genesis_test_compressed.ply");
        const auto &path = sample.path;
        CHECK(ResourceIO::writeFile(path, bytes.data(), bytes.size()));

        Gaussian::GaussianSplatCloud cloud;
        std::string err;
        CHECK(cloud.load(path, &err));
        CHECK(cloud.count() == 1);
        if (cloud.count() != 1) return;
        CHECK(cloud.shDegree() == 1);
        CHECK(cloud.stats().format == "compressed_ply");
        CHECK(std::fabs(cloud.splats()[0].position.x - 2.0f) < 1e-3f);
        CHECK(std::fabs(cloud.splats()[0].position.y - (-2.0f)) < 1e-3f);
        CHECK(std::fabs(cloud.splats()[0].scale.x - std::exp(-1.0f)) < 1e-3f);
        CHECK(std::fabs(cloud.splats()[0].color.r - 1.0f) < 1e-3f);
        CHECK(std::fabs(cloud.splats()[0].opacity - (230.0f / 255.0f)) < 1e-3f);
        CHECK(cloud.splats()[0].rotation.w > 0.99f);
        CHECK(cloud.shRest().size() == 9u);
        if (cloud.shRest().size() != 9u) return;
        CHECK(std::fabs(cloud.shRest()[0] - 4.0f) < 0.05f);   // R[0]
        CHECK(std::fabs(cloud.shRest()[8] - (-4.0f)) < 0.05f); // B[2]

        CHECK(ResourceIO::writeFile(path, bytes.data(), bytes.size() - 1));
        CHECK(!cloud.load(path, &err) && !cloud.loaded());
        bytes[hdr.find("min_scale_x")] = 'X';
        CHECK(ResourceIO::writeFile(path, bytes.data(), bytes.size()));
        CHECK(!cloud.load(path, &err) && !cloud.loaded());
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

        SampleFile sample("genesis_test_be.ply");
        const auto &path = sample.path;
        CHECK(ResourceIO::writeFile(path, bytes.data(), bytes.size()));

        Gaussian::GaussianSplatCloud cloud;
        std::string err;
        CHECK(cloud.load(path, &err));
        CHECK(cloud.count() == 1);
        if (cloud.count() != 1) return;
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
    std::vector<Gaussian::ProjectedSplat> v_unrot, v_rot_both, v_rot_cloud_only;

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
    std::vector<Gaussian::ProjectedSplat> verts;
    CHECK(renderer.projectAndSortBatch(cam, 256.0f, 256.0f, batch, 2u, verts, true) == 4);
    CHECK(verts.size() == 4);
    if (verts.size() != 4) return;

    // Expected far-to-near order: yellow (d=4) -> green (d=3) -> blue (d=2) -> red (d=1).
    CHECK(verts[0].color[0] > 0.9f && verts[0].color[1] > 0.9f && verts[0].color[2] < 0.1f);
    CHECK(verts[1].color[0] < 0.1f && verts[1].color[1] > 0.9f && verts[1].color[2] < 0.1f);
    CHECK(verts[2].color[0] < 0.1f && verts[2].color[1] < 0.1f && verts[2].color[2] > 0.9f);
    CHECK(verts[3].color[0] > 0.9f && verts[3].color[1] < 0.1f && verts[3].color[2] < 0.1f);
}

TEST_GPU(gaussian, gpu_compute_matches_cpu_ewa_and_multi_cloud_sort)
{
    gpu_test::TestEngine te;
    if (!te.init(192, 144, false, false))
    {
        CHECK(false);
        return;
    }
    auto &rs = te.engine.render();
#if GENESIS_RHI_WEBGPU
    // Native WebGPU renders from SPIR-V. Also validate each portable WGSL
    // module so desktop coverage includes the browser shader payloads.
    if (gpu_test::g_backend == RHI::BackendType::WebGPU)
    {
        auto *device = static_cast<RHI::WebGPUDevice *>(rs.device());
        for (const char *name : kGaussianShaders)
        {
            const auto *bin = Shaders::findShader(name);
            CHECK_MSG(bin && bin->wgsl && bin->wgsl_size, name);
            if (!bin || !bin->wgsl) continue;
            WGPUShaderSourceWGSL wgsl{};
            wgsl.chain.sType = WGPUSType_ShaderSourceWGSL;
            wgsl.code = {bin->wgsl, bin->wgsl_size};
            WGPUShaderModuleDescriptor descriptor{};
            descriptor.nextInChain = &wgsl.chain;
            device->pushValidationScope();
            auto module = wgpuDeviceCreateShaderModule(device->wgDevice(), &descriptor);
            const bool valid = device->popValidationScope(name);
            CHECK_MSG(module && valid, name);
            if (module) wgpuShaderModuleRelease(module);
        }
    }
#endif
    const auto &caps = rs.device()->info();
    const bool expect_gpu = caps.supports_compute && caps.max_compute_threads_x >= 256 && caps.max_compute_storage_buffers >= 5 &&
                            caps.supports_indirect_draw && caps.max_uniform_buffer_range >= 320;
    CHECK(rs.supportsGaussianGpuCompute() == expect_gpu);
    te.addCamera(Math::Vec3(0, 2.0f, 6.0f), Math::Vec3(0, 1.8f, 0), 45.0f);
    rs.settings().show_skybox = false;
    rs.settings().use_ibl = false;
    rs.settings().ambient_intensity = 0.0f;
    rs.settings().tonemap_mode = Render::TonemapMode::None;
    rs.settings().exposure = 1.0f;
    rs.settings().gamma = 1.0f;
    rs.settings().framegraph = false;

    // 1. Pixel parity on 12,000-splat PLY (CPU EWA vs GPU Compute EWA)
    Gaussian::GaussianSplatCloud cloud;
    std::string err;
    CHECK(cloud.load(gpu_test::assetPath("splats/genesis_gaussians.ply"), &err));
    if (!cloud.loaded()) return;

    Gaussian::SplatSettings sset = Gaussian::SplatSettings::gsplatExact();
    sset.depth_test = true;

    rs.settings().gaussian_compute_mode = Render::GaussianComputeMode::Cpu;
    rs.submitGaussianCloud(&cloud, sset);
    gpu_test::Image img_cpu;
    CHECK(te.capture(img_cpu));
    CHECK(!rs.lastGaussianStats().used_gpu_compute);

    if (!expect_gpu)
    {
        rs.settings().gaussian_compute_mode = Render::GaussianComputeMode::Gpu;
        rs.submitGaussianCloud(&cloud, sset);
        gpu_test::Image failed;
        CHECK(!te.capture(failed));
        CHECK(!failed.valid() && rs.lastGaussianStats().failed && !rs.lastGaussianStats().diagnostic.empty());
    }
    rs.settings().gaussian_compute_mode = expect_gpu ? Render::GaussianComputeMode::Gpu : Render::GaussianComputeMode::Auto;
    rs.submitGaussianCloud(&cloud, sset);
    gpu_test::Image img_gpu;
    CHECK(te.capture(img_gpu));
    CHECK(rs.lastGaussianStats().used_gpu_compute == expect_gpu);

    CHECK(!rs.lastGaussianStats().failed);
    CHECK(rs.lastGaussianStats().visible_known);
    CHECK(rs.lastGaussianStats().diagnostic.empty() == expect_gpu);
    CHECK(img_cpu.valid() && img_gpu.valid());
    CHECK(img_cpu.width == img_gpu.width && img_cpu.height == img_gpu.height);
    if (img_cpu.width != img_gpu.width || img_cpu.height != img_gpu.height) return;
    if (!img_cpu.valid() || !img_gpu.valid()) return;
    CHECK(img_gpu.countAbove(0.2f) > 300u);
    CHECK(img_gpu.countAbove(0.2f) < img_gpu.width * img_gpu.height / 2u);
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
    GEN_LOG_INFO("[3DGS] 12k RGB MAE %.6f, %zu submitted", mae, rs.lastGaussianStats().drawn);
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

    auto near_settings = sset;
    near_settings.alpha_cutoff = 0.08f;
    near_settings.max_alpha = 0.85f;
    rs.submitGaussianCloud(&cloud_red, near_settings);
    rs.submitGaussianCloud(&cloud_blue, sset);
    gpu_test::Image gpu_overlap;
    CHECK(te.capture(gpu_overlap));
    CHECK(rs.lastGaussianStats().used_gpu_compute == expect_gpu);
    if (!gpu_overlap.valid()) return;
    uint8_t cr = 0, cg = 0, cb = 0, ca = 0;
    gpu_overlap.at(gpu_overlap.width / 2, gpu_overlap.height / 2, cr, cg, cb, ca);
    CHECK(cr > 180);
    CHECK(cb < 50);
    CHECK(cr < 224 && cb > 25);
    rs.submitGaussianCloud(&cloud_blue, sset);
    rs.submitGaussianCloud(&cloud_red, near_settings);
    gpu_test::Image reversed;
    CHECK(te.capture(reversed));
    CHECK(reversed.maxAbsDifference(gpu_overlap) < 0.01f);

    // The last two equal keys straddle a tile boundary. Every bit of
    // all eight 32-bit mask words is set in the first two tiles. Only
    // one lane participates in the last tile.
    std::vector<Gaussian::Splat> ties(513, near_red);
    for (auto &point : ties)
    {
        point.color = {0, 1, 0, 1};
        point.scale = Math::Vec3(0.07f);
    }
    ties[511] = near_red;
    ties[512] = near_red;
    ties[512].color = far_blue.color;
    Gaussian::GaussianSplatCloud tied_cloud;
    CHECK(tied_cloud.setSplats(std::move(ties)));
    auto tied_settings = sset;
    tied_settings.max_alpha = 0.75f;
    gpu_test::Image tied, reference;
    rs.submitGaussianCloud(&tied_cloud, tied_settings);
    CHECK(te.capture(tied));
    CHECK(rs.lastGaussianStats().used_gpu_compute == expect_gpu);
    if (!tied.valid()) return;
    tied.at(tied.width / 2, tied.height / 2, cr, cg, cb, ca);
    CHECK(cb > 185 && cb < 195 && cr > 42 && cr < 53);
    rs.settings().gaussian_compute_mode = Render::GaussianComputeMode::Cpu;
    rs.submitGaussianCloud(&tied_cloud, tied_settings);
    CHECK(te.capture(reference));
    CHECK(tied.meanAbsDifference(reference) < 0.001f);
    rs.settings().gaussian_compute_mode = Render::GaussianComputeMode::Auto;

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
    rs.submitGaussianCloud(&big_cloud, sset);
    gpu_test::Image big_img;
    CHECK(te.capture(big_img));
    CHECK(rs.lastGaussianStats().used_gpu_compute == expect_gpu);
    CHECK(rs.lastGaussianStats().drawn == 20000u);
    if (!big_img.valid()) return;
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

        rs.settings().gaussian_compute_mode = Render::GaussianComputeMode::Cpu;
        rs.submitGaussianCloud(&sh_cloud, sh_set);
        gpu_test::Image sh_cpu;
        CHECK(te.capture(sh_cpu));

        rs.settings().gaussian_compute_mode = Render::GaussianComputeMode::Auto;
        rs.submitGaussianCloud(&sh_cloud, sh_set);
        gpu_test::Image sh_gpu;
        CHECK(te.capture(sh_gpu));
        CHECK(rs.lastGaussianStats().used_gpu_compute == expect_gpu);

        uint8_t r0, g0, b0, a0, r1, g1, b1, a1;
        if (!sh_cpu.valid() || !sh_gpu.valid()) return;
        sh_cpu.at(sh_cpu.width / 2, sh_cpu.height / 2, r0, g0, b0, a0);
        sh_gpu.at(sh_gpu.width / 2, sh_gpu.height / 2, r1, g1, b1, a1);
        CHECK(std::abs((int)r0 - (int)r1) <= 2);
        CHECK(std::abs((int)g0 - (int)g1) <= 2);
        CHECK(std::abs((int)b0 - (int)b1) <= 2);
        // Confirm SH actually modulated color away from flat grey
        CHECK(std::abs((int)r1 - (int)b1) > 20 || std::abs((int)r1 - (int)g1) > 20);
    }

    // 5. FrameGraph path (`settings().framegraph = true`)
    {
        rs.settings().framegraph = true;
        rs.settings().gaussian_compute_mode = Render::GaussianComputeMode::Auto;
        rs.submitGaussianCloud(&cloud_red, sset);
        rs.submitGaussianCloud(&cloud_blue, sset);
        gpu_test::Image fg_img;
        CHECK(te.capture(fg_img));
        CHECK(rs.lastGaussianStats().used_gpu_compute == expect_gpu);
        uint8_t fr = 0, fg = 0, fb = 0, fa = 0;
        if (!fg_img.valid()) return;
        fg_img.at(fg_img.width / 2, fg_img.height / 2, fr, fg, fb, fa);
        CHECK(fr > 180);
        CHECK(fb < 50);
    }
}

TEST(gaussian, rejects_truncated_payloads_and_reads_spz_v1)
{
    SampleFile ply("incomplete.ply");
    SampleFile spz("sample.spz");
    SampleFile splat("incomplete.splat");
    Gaussian::GaussianSplatCloud cloud;
    std::string error;
    const std::string ascii = "ply\nformat ascii 1.0\nelement vertex 2\nproperty float x\n"
                              "property float y\nproperty float z\nend_header\n1 2 3\n";
    CHECK(ResourceIO::writeFile(ply.path, ascii.data(), ascii.size()));
    CHECK(!cloud.load(ply.path, &error) && !cloud.loaded() && cloud.count() == 0);
    const std::string huge = "ply\nformat binary_little_endian 1.0\nelement vertex 4294967295\n"
                             "property float x\nproperty float y\nproperty float z\nend_header\n1234";
    CHECK(ResourceIO::writeFile(ply.path, huge.data(), huge.size()));
    CHECK(!cloud.load(ply.path, &error) && !cloud.loaded());
    const uint8_t raw[] = {'N','G','S','P', 1,0,0,0, 1,0,0,0, 0,0,0,0,
                           0,60, 0,192, 0,0, 255, 128,128,128, 160,160,160, 128,128,128};
    CHECK(ResourceIO::writeFile(spz.path, raw, sizeof(raw)));
    CHECK(cloud.load(spz.path, &error) && cloud.count() == 1);
    if (cloud.loaded())
    {
        CHECK(cloud.splats()[0].position.x == 1.0f);
        CHECK(cloud.splats()[0].position.y == -2.0f);
    }
    CHECK(ResourceIO::writeFile(spz.path, raw, sizeof(raw) - 1));
    CHECK(!cloud.load(spz.path, &error) && !cloud.loaded());
    CHECK(ResourceIO::writeFile(splat.path, raw, sizeof(raw) - 1));
    CHECK(!cloud.load(splat.path, &error) && !cloud.loaded());
}

TEST(gaussian, orthographic_projection_uses_camera_matrix)
{
    Render::CameraState cam;
    cam.orthographic = true;
    cam.ortho_size = 2.0f;
    cam.aspect = 2.0f;
    cam.lookAt({0, 0, 5}, {0, 0, 0});
    cam.update();
    Gaussian::Splat a;
    a.position = {1, 0.5f, 2};
    a.scale = {0.1f, 0.25f, 0.1f};
    auto b = a;
    b.position.z = -4;
    auto clipped = a;
    clipped.position.z = 4.99f;
    Gaussian::GaussianSplatCloud cloud;
    CHECK(cloud.setSplats({a, b, clipped}));
    Gaussian::GaussianSplatRenderer cpu;
    std::vector<Gaussian::ProjectedSplat> out;
    CHECK(cpu.projectAndSort(cam, 400, 200, cloud, Gaussian::SplatSettings::gsplatExact(), out) == 2);
    if (out.size() != 2) return;
    CHECK(std::fabs(out[0].ndc_x - 0.5f) < 1e-5f && std::fabs(out[0].ndc_y - 0.5f) < 1e-5f);
    CHECK(std::fabs(out[0].ndc_x - out[1].ndc_x) < 1e-5f);
    CHECK(std::fabs(out[0].axis1_y - out[1].axis1_y) < 1e-5f);
    CHECK(std::fabs(out[0].axis1_y) > 0.3f && std::fabs(out[0].axis1_x) < 1e-5f);
}

TEST_GPU(gaussian, orthographic_pipeline_graph_reload_and_reset)
{
    gpu_test::TestEngine te;
    if (!te.init(192, 128, false, false)) return;
    te.addCamera({0, 0, 5}, {0, 0, 0});
    auto &world = te.engine.world();
    auto *camera = world.getComponent<ECS::CameraComponent>(world.findEntity("camera"));
    CHECK(camera);
    if (!camera) return;
    camera->orthographic = true;
    camera->ortho_size = 2;
    auto &rs = te.engine.render();
    auto &settings = rs.settings();
    settings.show_skybox = false;
    settings.use_ibl = false;
    settings.tonemap_mode = Render::TonemapMode::None;
    settings.gamma = 1;
    settings.use_pipeline_graph = true;
    auto &graph = rs.pipelineGraph();
    graph.clear();
    const auto pass = graph.addNode(Render::GraphNodeKind::ScenePass, {});
    const auto output = graph.addNode(Render::GraphNodeKind::ViewportOutput, {});
    CHECK(graph.addLink(pass, 0, output, 0));
    Gaussian::Splat point;
    point.position = {0, 0, -3};
    point.scale = {0.25f, 0.45f, 0.1f};
    point.color = {1, 0, 0, 1};
    Gaussian::GaussianSplatCloud cloud;
    CHECK(cloud.setSplats({point}));
    auto s = Gaussian::SplatSettings::gsplatExact();
    s.depth_test = true;
    s.sort = false;
    auto capture = [&](Render::GaussianComputeMode mode, gpu_test::Image &image)
    {
        settings.gaussian_compute_mode = mode;
        rs.submitGaussianCloud(&cloud, s);
        CHECK(te.capture(image));
        CHECK(rs.lastGaussianStats().total == 1 && rs.lastGaussianStats().drawn == 1);
        CHECK(rs.lastGaussianStats().used_gpu_compute ==
              (mode != Render::GaussianComputeMode::Cpu && rs.supportsGaussianGpuCompute()));
    };
    gpu_test::Image cpu, first, second, empty;
    capture(Render::GaussianComputeMode::Cpu, cpu);
    capture(Render::GaussianComputeMode::Auto, first);
    CHECK(cpu.maxAbsDifference(first) < 0.015f);
    CHECK(first.averageChannel(0) > 0.01f && first.averageChannel(2) < 0.001f);
    const auto generation = cloud.generation();
    point.position.z = 3;
    point.color = {0, 0, 1, 1};
    CHECK(cloud.setSplats({point}) && cloud.generation() != generation);
    capture(Render::GaussianComputeMode::Auto, second);
    CHECK(second.averageChannel(0) < 0.001f);
    CHECK(std::fabs(second.averageChannel(2) - first.averageChannel(0)) < 0.001f);
    CHECK(te.capture(empty));
    CHECK(empty.averageLuminance() < 0.001f);
    CHECK(rs.lastGaussianStats().total == 0 && rs.lastGaussianStats().drawn == 0);
    CHECK(!rs.lastGaussianStats().used_gpu_compute && rs.lastGaussianStats().diagnostic.empty());
}
