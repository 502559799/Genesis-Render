/*
 * Genesis Render - WebGPU-specific RHI backend tests.
 *
 * The whole translation unit compiles to an empty object when WebGPU is not
 * built (GENESIS_RHI_WEBGPU=0), so it is safe to glob into every configuration.
 * The tests create their own headless WebGPU device and only run when the
 * suite was invoked with --backend webgpu (or the webgpu matrix entry).
 */
#include "test_framework.hpp"

#if defined(GENESIS_RHI_WEBGPU) && GENESIS_RHI_WEBGPU

#include "test_gpu_utils.hpp"

#include "rhi/rhi.hpp"
#include "rhi/webgpu/webgpu_device.hpp"

#include <cstdint>
#include <cstring>
#include <vector>

using namespace Genesis;

namespace
{
    // Returns fraction of non-zero 16-bit texels read back from one cube layer.
    float cubeLayerNonZero(RHI::RHIDevice *dev, RHI::RHITexture *tex, uint32_t face)
    {
        if (!dev || !tex) return 0.0f;
        const uint32_t w = tex->width();
        const uint32_t h = tex->height();
        const uint32_t bpp = RHI::pixelFormatBytesPerPixel(tex->format());
        std::vector<uint8_t> px(size_t(w) * h * bpp, 0);
        RHI::RHICommandBuffer *cb = dev->createCommandBuffer(RHI::CommandBufferUsage::OneTimeSubmit);
        bool ok = cb && cb->readImagePixels(tex, 0, face, px.data(), (uint32_t)px.size());
        if (cb) dev->destroyCommandBuffer(cb);
        if (!ok) return -1.0f;
        const size_t words = px.size() / 2;
        size_t nz = 0;
        for (size_t i = 0; i < words; ++i)
        {
            uint16_t v;
            memcpy(&v, px.data() + i * 2, 2);
            if (v != 0) ++nz;
        }
        return words ? float(nz) / float(words) : 0.0f;
    }
} // namespace

TEST_GPU(webgpu_rhi, cube_face_clear_and_layer_readback)
{
    if (gpu_test::g_backend != RHI::BackendType::WebGPU) SKIP("WebGPU-only RHI test");

    RHI::DeviceDesc dd;
    dd.backend = RHI::BackendType::WebGPU;
    dd.headless = true;
    RHI::RHIDevice *dev = RHI::RHIDevice::create(dd);
    CHECK_MSG(dev != nullptr, "webgpu device created");
    if (!dev) return;

    constexpr uint32_t N = 16;
    RHI::TextureDesc td;
    td.type = RHI::TextureType::TexCube;
    td.format = RHI::PixelFormat::RGBA8_UNORM;
    td.width = td.height = N;
    td.mip_levels = 1;
    td.array_layers = 1;
    td.usage = (uint32_t)RHI::TextureUsageFlagBits::RenderTarget |
               (uint32_t)RHI::TextureUsageFlagBits::Sampled |
               (uint32_t)RHI::TextureUsageFlagBits::TransferSrc;
    RHI::RHITexture *cube = dev->createTexture(td);
    CHECK_MSG(cube != nullptr, "cube texture created");

    RHI::RenderPassDesc rp;
    rp.attachment_count = 1;
    rp.attachments[0].format = RHI::PixelFormat::RGBA8_UNORM;
    rp.attachments[0].load_op = RHI::LoadOp::Clear;
    rp.attachments[0].store_op = RHI::StoreOp::Store;
    RHI::RHIRenderPass *pass = dev->createRenderPass(rp);

    const uint8_t face_color[6][4] = {
        {255, 32, 32, 255}, {32, 255, 32, 255}, {32, 32, 255, 255},
        {255, 255, 32, 255}, {255, 32, 255, 255}, {32, 255, 255, 255}};

    std::vector<RHI::RHIFramebuffer *> fbs;
    for (uint32_t face = 0; face < 6; ++face)
    {
        RHI::FramebufferDesc fd;
        fd.render_pass = rp;
        fd.width = fd.height = N;
        fd.attachments.push_back(RHI::FramebufferDesc::Attachment{cube, 0, face});
        RHI::RHIFramebuffer *fb = dev->createFramebuffer(fd);
        CHECK_MSG(fb != nullptr, "cube face framebuffer created");
        fbs.push_back(fb);
    }

    // Record all six clear passes into ONE command buffer (like IBL bake).
    RHI::RHICommandBuffer *batch = dev->createCommandBuffer(RHI::CommandBufferUsage::OneTimeSubmit);
    batch->begin(RHI::CommandBufferUsage::OneTimeSubmit);
    for (uint32_t face = 0; face < 6; ++face)
    {
        RHI::RenderPassBeginInfo bi;
        bi.clear_count = 1;
        bi.clears[0].color[0] = face_color[face][0] / 255.0f;
        bi.clears[0].color[1] = face_color[face][1] / 255.0f;
        bi.clears[0].color[2] = face_color[face][2] / 255.0f;
        bi.clears[0].color[3] = 1.0f;
        batch->beginRenderPass(pass, fbs[face], bi);
        batch->endRenderPass();
    }
    batch->end();
    dev->submitAndWait(batch);
    dev->destroyCommandBuffer(batch);

    for (uint32_t face = 0; face < 6; ++face)
    {
        std::vector<uint8_t> pixels(size_t(N) * N * 4, 0);
        RHI::RHICommandBuffer *rb = dev->createCommandBuffer(RHI::CommandBufferUsage::OneTimeSubmit);
        bool ok = rb && rb->readImagePixels(cube, 0, face, pixels.data(), (uint32_t)pixels.size());
        if (rb) dev->destroyCommandBuffer(rb);
        CHECK_MSG(ok, "cube layer readback");

        bool match = true;
        for (size_t i = 0; ok && i < pixels.size(); i += 4)
        {
            for (int c = 0; c < 3; ++c)
            {
                int delta = int(pixels[i + c]) - int(face_color[face][c]);
                if (delta < -10 || delta > 10) match = false;
            }
        }
        CHECK_MSG(match, "cube face clear colour matches the requested layer");
        dev->destroyFramebuffer(fbs[face]);
    }

    dev->destroyRenderPass(pass);
    dev->destroyTexture(cube);

    // ---- RGBA16F multi-mip cube: coloured clear on face 2, raw half readback
    {
        RHI::TextureDesc fd16;
        fd16.type = RHI::TextureType::TexCube;
        fd16.format = RHI::PixelFormat::RGBA16_SFLOAT;
        fd16.width = fd16.height = 16;
        fd16.mip_levels = 4;
        fd16.array_layers = 1;
        fd16.usage = (uint32_t)RHI::TextureUsageFlagBits::RenderTarget |
                     (uint32_t)RHI::TextureUsageFlagBits::Sampled |
                     (uint32_t)RHI::TextureUsageFlagBits::TransferSrc;
        RHI::RHITexture *cube16 = dev->createTexture(fd16);
        CHECK_MSG(cube16 != nullptr, "float cube created");
        RHI::RenderPassDesc rp16;
        rp16.attachment_count = 1;
        rp16.attachments[0].format = RHI::PixelFormat::RGBA16_SFLOAT;
        RHI::RHIRenderPass *pass16 = dev->createRenderPass(rp16);
        RHI::FramebufferDesc fbd;
        fbd.render_pass = rp16;
        fbd.width = fbd.height = 16;
        fbd.attachments.push_back(RHI::FramebufferDesc::Attachment{cube16, 0, 2});
        RHI::RHIFramebuffer *fb16 = dev->createFramebuffer(fbd);

        struct C16
        {
            RHI::RHIRenderPass *p;
            RHI::RHIFramebuffer *f;
        };
        C16 c16{pass16, fb16};
        dev->submitImmediate(
            [](RHI::RHICommandBuffer *cmd, void *u) {
                C16 *x = static_cast<C16 *>(u);
                RHI::RenderPassBeginInfo bi;
                bi.clear_count = 1;
                bi.clears[0].color[0] = 1.0f;
                bi.clears[0].color[1] = 0.5f;
                bi.clears[0].color[2] = 0.25f;
                cmd->beginRenderPass(x->p, x->f, bi);
                cmd->endRenderPass();
            },
            &c16);

        float nz = cubeLayerNonZero(dev, cube16, 2);
        GEN_LOG_INFO("[webgpu-test] RGBA16F cube face2 nonzero=%.3f", nz);
        CHECK_MSG(nz > 0.5f, "float cube layer clear read back");

        dev->destroyFramebuffer(fb16);
        dev->destroyRenderPass(pass16);
        dev->destroyTexture(cube16);
    }

    dev->shutdown();
    delete dev;
}

TEST_GPU(webgpu_rhi, ibl_cubemap_faces_have_content_after_bake)
{
    if (gpu_test::g_backend != RHI::BackendType::WebGPU) SKIP("WebGPU-only RHI test");

    gpu_test::TestEngine te;
    if (!te.init(64, 64)) return;

    Render::RenderSystem::IblBakeSettings cfg;
    cfg.cubemap_size = 32;
    cfg.irradiance_size = 16;
    cfg.prefiltered_size = 32;
    cfg.brdf_lut_size = 32;
    cfg.prefilter_samples = 32;
    bool baked = te.engine.render().bakeProceduralIBL(cfg);
    CHECK_MSG(baked, "procedural IBL baked");

    auto *wg = static_cast<RHI::WebGPUDevice *>(te.engine.device());
    CHECK_MSG(wg != nullptr, "webgpu device reachable");
    if (!wg) return;

    for (const char *name : {"ibl.env_cube", "ibl.irradiance", "ibl.prefiltered"})
    {
        RHI::WebGPUTexture *tex = wg->findTextureByName(name);
        CHECK_MSG(tex != nullptr, "ibl cubemap texture exists");
        if (!tex) continue;
        float nz0 = cubeLayerNonZero(wg, tex, 0);
        float nz3 = cubeLayerNonZero(wg, tex, 3);
        GEN_LOG_INFO("[webgpu-test] %s face0 nonzero=%.3f face3=%.3f", name, nz0, nz3);
        CHECK_MSG(nz0 > 0.01f, "cube face 0 has baked texels");
        CHECK_MSG(nz3 > 0.01f, "cube face 3 has baked texels");
    }
}

#endif // GENESIS_RHI_WEBGPU
