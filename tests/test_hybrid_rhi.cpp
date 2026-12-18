/*
 * Genesis Render - unified hybrid raster/ray tracing RHI regression tests
 */
#include "test_framework.hpp"
#include "test_gpu_utils.hpp"

#include "foundation_layer/file.hpp"
#include "foundation_layer/memory.hpp"
#include "renderer/hybrid_pipeline.hpp"
#include "renderer/render_scene.hpp"
#include "resource/procedural_mesh.hpp"
#include "rhi/hybrid_scheduler.hpp"
#include "rhi/rhi_raytracing.hpp"
#include "rt/cpu_bvh.hpp"
#include "rt/hybrid_baker.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

using namespace Genesis;

namespace
{
    class MallocAllocator final : public Allocator
    {
    public:
        void *allocate(size_t size, size_t alignment) override { return std::malloc(size); }
        void *allocate(size_t size, size_t alignment, const char *file, int32_t line) override { return std::malloc(size); }
        void deallocate(void *ptr) override { std::free(ptr); }
    };

    RT::BLAS makeReferenceBLAS()
    {
        static const Math::Vec3 positions[] = {
            Math::Vec3(-1, -1, 0), Math::Vec3(1, -1, 0), Math::Vec3(0, 1, 0)};
        static const uint32_t indices[] = {0, 1, 2};
        RT::BLAS blas;
        std::string error;
        blas.build(positions, 3, indices, 3, &error);
        return blas;
    }
}

TEST(hybrid_rhi, capability_decisions_use_provider_flags)
{
    RHI::DeviceInfo info;
    info.backend = RHI::BackendType::Metal;
    info.supports_compute = true;
    RHI::RayTracingCapabilities primary, portable;
    auto choice = [&] { return RHI::selectHybrid(info, &primary, &portable); };
    CHECK(choice().path == RHI::HybridPath::Unavailable);
    primary.hardware_ray_tracing = primary.acceleration_structures = primary.trace_rays = true;
    // Having a TraceRays pipeline alone does not imply inline triangle queries.
    portable.software_fallback = portable.acceleration_structures = portable.portable_compute_dispatch = true;
    CHECK(choice().path == RHI::HybridPath::ComputeBVH);
    CHECK(choice().feature.support == RHI::Support::Degraded && *choice().feature.reason);
    primary.inline_ray_query = true;
    CHECK(choice().path == RHI::HybridPath::NativeInline);
    CHECK(choice().feature.support == RHI::Support::Full);
    info.supports_compute = false;
    CHECK(choice().path == RHI::HybridPath::Unavailable);
    info.backend = RHI::BackendType::OpenGL;
    CHECK(choice().path == RHI::HybridPath::FragmentBVH);
    CHECK(RHI::selectHybrid(info, nullptr, nullptr).path == RHI::HybridPath::Unavailable);
    CHECK(RHI::sphereTrace(false).support == RHI::Support::Degraded);
}

TEST(hybrid_rhi, distinguish_device_probes_from_enabled_routes)
{
    using namespace RHI;
    DeviceInfo info;
    info.backend = BackendType::Vulkan;
    info.supports_compute = true;
    info.probes.compute = {ProbeState::Exposed, "compute"};
    RayTracingCapabilities portable;
    portable.software_fallback = portable.acceleration_structures = portable.portable_compute_dispatch = true;
    auto row = [&](const char *id) {
        for (const auto &f : capabilityMatrix(info, &portable, &portable))
            if (!std::strcmp(f.id, id)) return f;
        CHECK(false);
        return Feature{};
    };
    CHECK(row("mesh_shader").cause == Cause::Unknown);
    info.probes.mesh = {ProbeState::Exposed, "meshShader"};
    info.probes.task = {ProbeState::DriverLimited, "taskShader"};
    CHECK(row("mesh_shader").cause == Cause::EngineMissing);
    CHECK(row("mesh_shader").support == Support::Unavailable);
    CHECK(row("task_shader").cause == Cause::DriverLimited);
    info.supports_mesh_shader = true;
    CHECK(row("mesh_shader").implementation == Implementation::Native);
    CHECK(row("mesh_shader").cause == Cause::None);
    info.probes.rate_map = {ProbeState::HardwareUnsupported, "explicit device rejection"};
    CHECK(row("vrs").cause == Cause::HardwareUnsupported);
    info.probes.sparse_2d = {ProbeState::ApiLimited, "no sparse API"};
    CHECK(row("virtual_textures").cause == Cause::None);
    CHECK(row("virtual_textures").prerequisite.state == ProbeState::ApiLimited);
    info.probes.sparse_2d = {ProbeState::Exposed, "sparse texture"};
    CHECK(row("virtual_textures").support == Support::Full);
    CHECK(row("virtual_textures").implementation == Implementation::Portable);
    info.probes.inline_query = {ProbeState::Exposed, "rayQuery"};
    info.probes.trace_rays = {ProbeState::DriverLimited, "pipeline"};
    CHECK(row("inline_query").cause == Cause::NotEnabled);
    CHECK(std::strstr(row("inline_query").reason, "not enabled") != nullptr);
    CHECK(row("trace_rays").cause == Cause::DriverLimited);
    CHECK(row("hybrid_trace").implementation == Implementation::Portable);
    CHECK(row("hybrid_trace").cause == Cause::NotEnabled);
    info.probes.rt_init_failed = true;
    CHECK(row("hybrid_trace").cause == Cause::RuntimeFailure);
    CHECK(row("inline_query").cause == Cause::RuntimeFailure);
    CHECK(row("trace_rays").cause == Cause::DriverLimited);
    CHECK(row("acceleration_structures").implementation == Implementation::Emulated);
    CHECK(sphereTrace(false, info.probes.compute).cause == Cause::RuntimeFailure);
    CHECK(sphereTrace(false, {ProbeState::ApiLimited, "GL 4.1"}).cause == Cause::ApiLimited);
}

TEST(hybrid_rhi, moltenvk_diagnosis_requires_missing_extension_evidence)
{
    using namespace RHI;
    DeviceInfo info;
    info.backend = BackendType::Vulkan;
    info.supports_compute = true;
    RayTracingCapabilities portable;
    portable.software_fallback = portable.acceleration_structures = portable.portable_compute_dispatch = true;
    auto route = [&] { return selectHybrid(info, nullptr, &portable).feature; };
    auto &p = info.probes;
    p.inline_query = {ProbeState::DriverLimited, "Missing VK_KHR_ray_query", true};
    CHECK(!translationLimited(info, route()));
    info.vulkan.moltenvk = true;
    CHECK(translationLimited(info, route()));
    CHECK(route().cause == Cause::DriverLimited);
    p.inline_query = {ProbeState::DriverLimited, "rayQuery feature bit is false"};
    CHECK(!translationLimited(info, route()));
    p.inline_query = {ProbeState::Exposed, "rayQuery"};
    p.rt_dependencies = {ProbeState::DriverLimited, "Missing VK_KHR_acceleration_structure", true};
    CHECK(translationLimited(info, route()));
    p.rt_dependencies = {ProbeState::DriverLimited, "queue lacks compute"};
    CHECK(!translationLimited(info, route()));
    p.rt_dependencies = {ProbeState::Exposed, "ready"};
    p.query_init_failed = true;
    CHECK(!translationLimited(info, route()));
    p.mesh = {ProbeState::Exposed, "meshShader"};
    p.sparse_2d = {ProbeState::DriverLimited, "sparse residency unavailable"};
    for (const auto &f : capabilityMatrix(info, nullptr, &portable))
        if (f.cause == Cause::EngineMissing) CHECK(!translationLimited(info, f));
}

TEST(hybrid_rhi, independent_vulkan_query_and_pipeline_routes)
{
    using namespace RHI;
    DeviceInfo info;
    info.backend = BackendType::Vulkan;
    info.supports_compute = true;
    auto &p = info.probes;
    p.inline_query = p.trace_rays = p.indirect_rays = p.acceleration = {ProbeState::Exposed, "supported"};
    p.rt_dependencies = {ProbeState::DriverLimited, "Missing BDA"};
    RayTracingCapabilities rt, portable;
    portable.software_fallback = portable.acceleration_structures = portable.portable_compute_dispatch = true;
    auto row = [&](const char *id) {
        for (const auto &f : capabilityMatrix(info, &rt, &portable))
            if (!std::strcmp(f.id, id)) return f;
        CHECK(false);
        return Feature{};
    };
    for (auto id : {"inline_query", "trace_rays", "ray_queue", "hybrid_trace", "acceleration_structures"})
    {
        CHECK(row(id).cause == Cause::DriverLimited);
        CHECK(row(id).prerequisite.state == ProbeState::Exposed);
    }
    CHECK(std::strstr(row("inline_query").reason, "Missing BDA") != nullptr);
    p.rt_dependencies = {ProbeState::Exposed, "AS + BDA"};
    rt.hardware_ray_tracing = rt.acceleration_structures = rt.inline_ray_query = true;
    p.pipeline_init_failed = true;
    CHECK(row("inline_query").support == Support::Full);
    CHECK(row("trace_rays").cause == Cause::RuntimeFailure);
    CHECK(row("ray_queue").cause == Cause::RuntimeFailure);
    CHECK(selectHybrid(info, &rt, &portable).path == HybridPath::NativeInline);
    p.pipeline_init_failed = false;
    p.query_init_failed = p.indirect_init_failed = true;
    rt.inline_ray_query = false;
    rt.trace_rays = true;
    CHECK(row("trace_rays").support == Support::Full);
    CHECK(row("ray_queue").cause == Cause::RuntimeFailure);
    CHECK(row("inline_query").cause == Cause::RuntimeFailure);
    CHECK(row("hybrid_trace").cause == Cause::RuntimeFailure);
    CHECK(selectHybrid(info, &rt, &portable).path == HybridPath::ComputeBVH);

    // A deliberate restriction must stay distinct from a failed query init.
    p.vulkan_query_only = p.rt_init_failed = true;
    p.indirect_init_failed = false;
    rt = {};
    CHECK(row("trace_rays").cause == Cause::NotEnabled);
    CHECK(row("ray_queue").cause == Cause::NotEnabled);
    CHECK(row("inline_query").cause == Cause::RuntimeFailure);
    CHECK(row("hybrid_trace").cause == Cause::RuntimeFailure);
}

TEST(hybrid_rhi, cpu_bvh_reference_and_binary_roundtrip)
{
    RT::BLAS blas = makeReferenceBLAS();
    CHECK(blas.valid());
    CHECK(blas.triangleCount() == 1);
    RT::Hit hit;
    CHECK(blas.rayCast(RT::Ray(Math::Vec3(0, 0, 5), Math::Vec3(0, 0, -1)), hit));
    CHECK_NEAR(hit.t, 5.0, 1e-5);
    CHECK_NEAR(hit.normal.z, 1.0, 1e-5);
    CHECK(blas.rayAny(RT::Ray(Math::Vec3(0, 0, 5), Math::Vec3(0, 0, -1))));
    CHECK(!blas.rayAny(RT::Ray(Math::Vec3(3, 0, 5), Math::Vec3(0, 0, -1))));

    std::vector<uint8_t> binary;
    std::string error;
    CHECK(blas.exportBinary(binary, &error));
    CHECK(!binary.empty());
    RT::BLAS imported;
    CHECK(imported.importBinary(binary, &error));
    CHECK(imported.ownsGeometry());
    RT::Hit imported_hit;
    CHECK(imported.rayCast(RT::Ray(Math::Vec3(0, 0, 5), Math::Vec3(0, 0, -1)), imported_hit));
    CHECK_NEAR(imported_hit.t, hit.t, 1e-5);
    std::vector<uint8_t> truncated = binary;
    truncated.resize(truncated.size() / 2);
    CHECK(!imported.importBinary(truncated, &error));
    CHECK(!error.empty());
}

TEST(hybrid_rhi, cpu_tlas_update_and_instance_transform)
{
    RT::BLAS blas = makeReferenceBLAS();
    Math::Mat4 transform = Math::Mat4::translate(Math::Vec3(2, 0, 0));
    std::vector<RT::Instance> instances;
    instances.emplace_back(&blas, transform, transform.inversed(), 0xff, 17);
    RT::TLAS tlas;
    std::string error;
    CHECK(tlas.rebuild(instances, &error));
    RT::Hit hit;
    CHECK(tlas.rayCast(RT::Ray(Math::Vec3(2, 0, 5), Math::Vec3(0, 0, -1)), hit));
    CHECK_NEAR(hit.t, 5.0, 1e-5);
    CHECK(hit.instanceIndex == 0);
    CHECK(hit.userData == 17);
    CHECK(!tlas.rayAny(RT::Ray(Math::Vec3(0, 0, 5), Math::Vec3(0, 0, -1))));

    transform = Math::Mat4::translate(Math::Vec3(2, 0, 2));
    instances[0].transform = transform;
    instances[0].inverseTransform = transform.inversed();
    CHECK(tlas.update(instances, &error));
    CHECK(tlas.rayCast(RT::Ray(Math::Vec3(2, 0, 5), Math::Vec3(0, 0, -1)), hit));
    CHECK_NEAR(hit.t, 3.0, 1e-5);
}

TEST(foundation, file_service_reads_success_and_failure)
{
    const std::string path = "/tmp/genesis_file_service_" +
                             std::to_string(std::chrono::high_resolution_clock::now().time_since_epoch().count()) + ".txt";
    FILE *file = std::fopen(path.c_str(), "wb");
    CHECK(file != nullptr);
    if (!file) return;
    const char text[] = "hello";
    CHECK(std::fwrite(text, 1, 5, file) == 5);
    std::fclose(file);

    MallocAllocator allocator;
    FileService *service = FileService::instance();
    FileReadResult whole = service->readText(path.c_str(), &allocator);
    CHECK(whole.size == 5);
    CHECK(whole.data != nullptr);
    if (whole.data)
    {
        CHECK(std::strcmp(whole.data, "hello") == 0);
        GenesisDealloc(whole.data, &allocator);
    }
    char *prefix = service->readText(path.c_str(), &allocator, 3);
    CHECK(prefix != nullptr);
    if (prefix)
    {
        CHECK(std::strcmp(prefix, "hel") == 0);
        GenesisDealloc(prefix, &allocator);
    }
    FileReadResult missing = service->readBin("/definitely/not/a/genesis/file", &allocator);
    CHECK(missing.data == nullptr);
    CHECK(missing.size == 0);
    CHECK(service->fileDelete(path.c_str()));
}

TEST_GPU(hybrid_rhi, shared_mesh_blas_tlas_async_and_compaction)
{
    gpu_test::TestEngine te;
    if (!te.init(64, 64, false, false)) { CHECK(false); return; }
    RHI::RHIDevice *device = te.engine.device();
    CHECK(device != nullptr);
    CHECK(device->graphics() != nullptr);
    RHI::IRHIRayTracing *rt = device->portableRayTracing();
    CHECK(rt != nullptr);
    if (!rt) return;
    CHECK(rt->capabilities().software_fallback || rt->capabilities().hardware_ray_tracing);

    MeshData mesh = Procedural::makeBox(2, 2, 2);
    Render::RenderScene &scene = te.engine.render().scene();
    const uint32_t mesh_index = scene.uploadHybridMesh(mesh, "hybrid_unit_box");
    CHECK(mesh_index != 0xFFFFFFFFu);
    CHECK(scene.buildHybridBLAS(mesh_index, true));
    Render::GpuMesh *gpu = scene.mesh(mesh_index);
    CHECK(gpu && gpu->blas);
    if (!gpu || !gpu->blas) return;
    CHECK(gpu->blas->sharedVertexBuffer() == gpu->vertex_buffer);
    CHECK(gpu->blas->sharedIndexBuffer() == gpu->index_buffer);
    CHECK(gpu->blas->ready());
    CHECK(gpu->blas->metadataBuffer() != nullptr);
    CHECK(gpu->blas->primitiveBuffer() != nullptr);

    RHI::AccelerationStructureInstance instance;
    instance.blas = gpu->blas;
    instance.user_data = 42;
    RHI::AccelerationStructureDesc tlas_desc;
    tlas_desc.type = RHI::AccelerationStructureType::TopLevel;
    tlas_desc.flags = (uint32_t)RHI::AccelerationStructureBuildFlagBits::AllowUpdate |
                      (uint32_t)RHI::AccelerationStructureBuildFlagBits::AllowCompaction;
    tlas_desc.name = "hybrid_unit_tlas";
    tlas_desc.instances = &instance;
    tlas_desc.instance_count = 1;
    RHI::RHIAccelerationStructure *tlas = rt->CreateAccelerationStructure(tlas_desc);
    CHECK(tlas != nullptr);
    if (!tlas) return;
    CHECK(rt->BuildAccelStructure(nullptr, tlas));
    RT::Hit hit;
    CHECK(rt->RayQuery(tlas, RT::Ray(Math::Vec3(0, 0, 5), Math::Vec3(0, 0, -1)), hit));
    CHECK_NEAR(hit.t, 4.0, 1e-4);
    CHECK(hit.userData == 42);

    instance.transform[11] = 2.0f;
    CHECK(rt->UpdateTLAS(nullptr, tlas, &instance, 1));
    CHECK(rt->RayQuery(tlas, RT::Ray(Math::Vec3(0, 0, 5), Math::Vec3(0, 0, -1)), hit));
    CHECK_NEAR(hit.t, 2.0, 1e-4);
    CHECK(rt->RayAny(tlas, RT::Ray(Math::Vec3(0, 0, 5), Math::Vec3(0, 0, -1))));

    const uint64_t old_revision = gpu->blas->buildRevision();
    RHI::RHIBuildTicket ticket = rt->BuildAccelStructureAsync(gpu->blas);
    if (rt->capabilities().software_fallback) CHECK(ticket != 0);
    CHECK(rt->WaitForBuild(ticket));
    CHECK(gpu->blas->buildRevision() > old_revision);
    CHECK(rt->CompactAccelStructure(nullptr, gpu->blas));
    CHECK(gpu->blas->compacted());
    CHECK(gpu->blas->compactedSizeBytes() == gpu->blas->sizeBytes());
    RHI::RHIBuildTicket refit_ticket = rt->BuildAccelStructureAsync(
        gpu->blas, RHI::AccelerationStructureBuildMode::Refit);
    CHECK(refit_ticket != 0);
    CHECK(rt->IsBuildComplete(refit_ticket));
    CHECK(rt->WaitForBuild(refit_ticket));

    // Updating a TLAS while an older full build is pending must not let that
    // stale snapshot overwrite the newer instance transform.
    RHI::RHIBuildTicket old_tlas = rt->BuildAccelStructureAsync(tlas);
    instance.transform[11] = 1.0f;
    CHECK(rt->UpdateTLAS(nullptr, tlas, &instance, 1));
    CHECK(rt->WaitForBuild(old_tlas));
    CHECK(rt->RayQuery(tlas, RT::Ray(Math::Vec3(0, 0, 5), Math::Vec3(0, 0, -1)), hit));
    CHECK_NEAR(hit.t, 3.0, 1e-4);

    // A TLAS worker may hold a raw BLAS dependency. Destruction waits for that
    // worker and refuses to leave a built TLAS with a dangling BLAS pointer.
    old_tlas = rt->BuildAccelStructureAsync(tlas);
    rt->DestroyAccelerationStructure(gpu->blas);
    CHECK(rt->WaitForBuild(old_tlas));
    CHECK(gpu->blas != nullptr && gpu->blas->ready());
    CHECK(std::strstr(rt->lastError(), "references") != nullptr);

    if (!rt->capabilities().opacity_micromaps)
    {
        RHI::AccelerationStructureDesc unsupported;
        unsupported.vertex_buffer = gpu->vertex_buffer;
        unsupported.vertex_stride = sizeof(Vertex);
        unsupported.vertex_count = gpu->vertex_count;
        unsupported.index_buffer = gpu->index_buffer;
        unsupported.index_count = gpu->index_count;
        unsupported.index_type = gpu->index_type;
        unsupported.cpu_positions = mesh.vertices.data();
        unsupported.cpu_indices = mesh.indices.data();
        unsupported.opacity_micromap.data = gpu->vertex_buffer;
        CHECK(rt->CreateAccelerationStructure(unsupported) == nullptr);
        CHECK(std::strstr(rt->lastError(), "opacity") != nullptr);
    }

    rt->DestroyAccelerationStructure(tlas);
}

TEST_GPU(hybrid_rhi, shared_buffer_offsets_match_cpu_reference)
{
    gpu_test::TestEngine te;
    if (!te.init(32, 32, false, false)) { CHECK(false); return; }
    RHI::RHIDevice *device = te.engine.device();
    RHI::IRHIRayTracing *rt = device->portableRayTracing();
    MeshData mesh;
    mesh.vertices.resize(6);
    mesh.indices = {0, 1, 2, 0, 1, 2};
    const Math::Vec3 positions[6] = {
        Math::Vec3(99, -1, 0), Math::Vec3(101, -1, 0), Math::Vec3(100, 1, 0),
        Math::Vec3(-1, -1, 0), Math::Vec3(1, -1, 0), Math::Vec3(0, 1, 0)};
    for (uint32_t i = 0; i < 6; ++i)
    {
        mesh.vertices[i].position[0] = positions[i].x;
        mesh.vertices[i].position[1] = positions[i].y;
        mesh.vertices[i].position[2] = positions[i].z;
        mesh.vertices[i].normal[2] = 1.0f;
    }
    RHI::BufferDesc vbd;
    vbd.size = mesh.vertices.size() * sizeof(Vertex);
    vbd.usage = (uint32_t)RHI::BufferUsageFlagBits::Vertex |
                (uint32_t)RHI::BufferUsageFlagBits::Storage |
                (uint32_t)RHI::BufferUsageFlagBits::AccelerationStructureInput;
    vbd.memory_usage = RHI::MemoryUsage::CpuToGpu;
    vbd.initial_data = mesh.vertices.data();
    vbd.initial_data_size = vbd.size;
    RHI::RHIBuffer *vb = device->createBuffer(vbd);
    RHI::BufferDesc ibd = vbd;
    ibd.size = mesh.indices.size() * sizeof(uint32_t);
    ibd.usage = (uint32_t)RHI::BufferUsageFlagBits::Index |
                (uint32_t)RHI::BufferUsageFlagBits::Storage |
                (uint32_t)RHI::BufferUsageFlagBits::AccelerationStructureInput;
    ibd.initial_data = mesh.indices.data();
    ibd.initial_data_size = ibd.size;
    RHI::RHIBuffer *ib = device->createBuffer(ibd);
    RHI::AccelerationStructureDesc desc;
    desc.vertex_buffer = vb;
    desc.vertex_offset = 3 * sizeof(Vertex);
    desc.vertex_stride = sizeof(Vertex);
    desc.vertex_count = 3;
    desc.index_buffer = ib;
    desc.index_offset = 3 * sizeof(uint32_t);
    desc.index_count = 3;
    desc.index_type = RHI::IndexType::UInt32;
    desc.cpu_positions = mesh.vertices.data();
    desc.cpu_indices = mesh.indices.data();
    RHI::RHIAccelerationStructure *blas = rt->CreateAccelerationStructure(desc);
    CHECK(blas != nullptr);
    CHECK(blas && rt->BuildAccelStructure(nullptr, blas));
    RHI::AccelerationStructureInstance instance;
    instance.blas = blas;
    RHI::AccelerationStructureDesc tlas_desc;
    tlas_desc.type = RHI::AccelerationStructureType::TopLevel;
    tlas_desc.instances = &instance;
    tlas_desc.instance_count = 1;
    RHI::RHIAccelerationStructure *tlas = rt->CreateAccelerationStructure(tlas_desc);
    CHECK(tlas && rt->BuildAccelStructure(nullptr, tlas));
    RT::Hit hit;
    CHECK(tlas && rt->RayQuery(tlas, RT::Ray(Math::Vec3(0, 0, 5), Math::Vec3(0, 0, -1)), hit));
    CHECK_NEAR(hit.t, 5.0, 1e-4);
    if (tlas) rt->DestroyAccelerationStructure(tlas);
    if (blas) rt->DestroyAccelerationStructure(blas);
    device->destroyBuffer(vb);
    device->destroyBuffer(ib);
}

TEST_GPU(hybrid_rhi, concurrent_graph_slots_preserve_passes_and_refit_in_place)
{
    gpu_test::TestEngine te;
    if (!te.init(96, 64, false, false)) { CHECK(false); return; }
    auto *device = te.engine.device();
    Render::RenderScene scene(device, nullptr, nullptr);
    auto mesh = Render::uploadHybridShowcase(scene);
    Render::HybridPipeline first, second;
    CHECK(first.initialize(device, 96, 64));
    CHECK(second.initialize(device, 96, 64, &scene, &mesh));
    if (!first.available() || !second.available()) return;
    first.shutdown();
    const auto *vb = second.sharedVertexBuffer();
    const auto *target = second.outputTexture();
    const auto *blas = second.blas();
    const auto *tlas = second.tlas();
    const auto b = blas->buildRevision(), t = tlas->buildRevision();
    mesh.surfaces.front().base_color = {1, 0, 0, 1};
    CHECK(second.updateFrameGeometry({}, mesh.surfaces, nullptr));
    CHECK(blas->buildRevision() == b && tlas->buildRevision() == t);
    auto &cpu = *scene.mesh(mesh.mesh_index)->hybrid_cpu_mesh;
    cpu.vertices.front().position[0] += 0.01f;
    CHECK(second.updateFrameGeometry({{0, 1}}, {}, nullptr));
    CHECK(blas->buildRevision() > b && tlas->buildRevision() > t);
    CHECK(second.sharedVertexBuffer() == vb && second.outputTexture() == target);
    CHECK(second.render({4, 3, 6}, {0, 0, 0}, 48));
    CHECK(second.resize(64, 48));
    CHECK(second.render({4, 3, 6}, {0, 0, 0}, 48));
}

TEST_GPU(hybrid_rhi, gbuffer_zero_copy_effects_and_resize)
{
    gpu_test::TestEngine te;
    if (!te.init(96, 64, false, false)) { CHECK(false); return; }
    const bool compute = te.engine.device()->info().supports_compute;
    Render::HybridPipeline pipeline;
    CHECK(pipeline.initialize(te.engine.device(), 96, 64));
    if (!pipeline.available())
    {
        CHECK_MSG(false, pipeline.lastError());
        return;
    }
    CHECK(pipeline.sharedVertexBuffer() != nullptr);
    CHECK(pipeline.sharedIndexBuffer() != nullptr);
    CHECK(pipeline.blas() != nullptr);
    CHECK(pipeline.tlas() != nullptr);
    CHECK(pipeline.blas()->sharedVertexBuffer() == pipeline.sharedVertexBuffer());
    CHECK(pipeline.blas()->sharedIndexBuffer() == pipeline.sharedIndexBuffer());
    CHECK(pipeline.gbufferPosition() != nullptr);
    CHECK(pipeline.gbufferNormal() != nullptr);
    CHECK(pipeline.gbufferAlbedo() != nullptr);
    CHECK(pipeline.gbufferMaterial() != nullptr);
    CHECK(pipeline.stats().shared_geometry_bytes == pipeline.sharedVertexBuffer()->size() + pipeline.sharedIndexBuffer()->size());

    const Math::Vec3 eye(4.2f, 3.0f, 6.2f);
    const Math::Vec3 target(0.0f, 0.65f, -0.2f);
    Render::HybridRenderSettings full;
    CHECK(pipeline.render(eye, target, 48.0f, full));
    CHECK((pipeline.selectedRoute().support == RHI::Support::Full) == pipeline.stats().hardware_ray_tracing);
    if (te.engine.device()->info().probes.vulkan_query_only)
        CHECK(pipeline.stats().hardware_ray_tracing == te.engine.device()->rayTracing()->capabilities().inline_ray_query);
    CHECK(pipeline.stats().ray_dispatches == 1);
    CHECK(pipeline.stats().denoise_dispatches == 1);
    CHECK(pipeline.stats().scheduler_passes == (compute ? 5u : 4u));
    CHECK(compute ? pipeline.stats().queue_switches >= 2 : pipeline.stats().queue_switches == 0);
    CHECK(pipeline.stats().automatic_barriers > 0);
    CHECK(pipeline.stats().cpu_readback_bytes == 0);
    CHECK(pipeline.stats().zero_copy_gbuffer);
    std::vector<uint8_t> traced;
    CHECK(pipeline.capturePixels(traced));
    CHECK(traced.size() == (size_t)96 * 64 * 4);
    CHECK(pipeline.stats().cpu_readback_bytes == traced.size());
    size_t non_black = 0;
    for (size_t i = 0; i + 3 < traced.size(); i += 4)
        if (traced[i] + traced[i + 1] + traced[i + 2] > 45) ++non_black;
    CHECK(non_black > 2000);
    const size_t top_pixel = ((size_t)4 * 96 + 48) * 4;
    CHECK(traced[top_pixel + 2] > traced[top_pixel]);
    CHECK(traced[top_pixel + 3] == 255);

    Render::HybridRenderSettings baseline;
    baseline.shadows = false;
    baseline.ambient_occlusion = false;
    baseline.reflections = false;
    baseline.denoise = false;
    baseline.diffuse_gi = false;
    CHECK(pipeline.render(eye, target, 48.0f, baseline));
    CHECK(pipeline.stats().cpu_readback_bytes == 0);
    std::vector<uint8_t> unassisted;
    CHECK(pipeline.capturePixels(unassisted));
    double mean_difference = 0.0;
    for (size_t i = 0; i < traced.size(); ++i)
        mean_difference += std::abs((int)traced[i] - (int)unassisted[i]);
    mean_difference /= std::max<size_t>(1, traced.size());
    CHECK(mean_difference > 0.1);

    // Check every effect independently. A single combined comparison can pass
    // even if a backend silently loses one of the light paths.
    for (auto setting : {&Render::HybridRenderSettings::shadows,
                         &Render::HybridRenderSettings::ambient_occlusion,
                         &Render::HybridRenderSettings::reflections,
                         &Render::HybridRenderSettings::diffuse_gi,
                         &Render::HybridRenderSettings::denoise})
    {
        auto variant = full;
        variant.*setting = false;
        CHECK(pipeline.render(eye, target, 48.0f, variant));
        std::vector<uint8_t> pixels;
        CHECK(pipeline.capturePixels(pixels));
        CHECK(pixels != traced);
    }

    // A TLAS refit must move secondary hits too. Only count pixels whose
    // directly visible material and lighting stayed fixed when we moved the sphere.
    const auto blas_revision = pipeline.blas()->buildRevision();
    const auto tlas_revision = pipeline.tlas()->buildRevision();
    const auto *vb = pipeline.sharedVertexBuffer();
    CHECK(pipeline.stats().instances == 5);
    CHECK(pipeline.stats().draw_calls == 1);
    CHECK(!pipeline.setInstanceTransform(1, Math::Mat4::scale({1, 0, 1})));
    CHECK(!pipeline.setInstanceTransform(99, Math::Mat4::identity()));
    CHECK(pipeline.tlas()->buildRevision() == tlas_revision);
    auto secondary = baseline;
    secondary.reflections = secondary.shadows = true;
    std::vector<uint8_t> lit_before, lit_after, direct_after;
    CHECK(pipeline.render(eye, target, 48.f, secondary) && pipeline.capturePixels(lit_before));
    const auto moved = Math::Mat4::translate({-0.7f, 1.2f, 0.2f}) * Math::Mat4::scale({0.8f, 1.2f, 0.75f});
    CHECK(pipeline.setInstanceTransform(1, moved));
    CHECK(pipeline.blas()->buildRevision() == blas_revision && pipeline.sharedVertexBuffer() == vb);
    CHECK(pipeline.tlas()->buildRevision() > tlas_revision);
    CHECK(pipeline.render(eye, target, 48.f, secondary) && pipeline.capturePixels(lit_after));
    CHECK(pipeline.render(eye, target, 48.f, baseline) && pipeline.capturePixels(direct_after));
    size_t secondary_changes = 0;
    if (lit_before.size() == unassisted.size() && lit_after.size() == unassisted.size() &&
        direct_after.size() == unassisted.size())
    {
        for (size_t i = 0; i < unassisted.size(); i += 4)
            if (!std::memcmp(&unassisted[i], &direct_after[i], 3) &&
                std::abs(int(lit_before[i]) - int(lit_after[i])) > 5) ++secondary_changes;
    }
    CHECK(secondary_changes > 3);
    CHECK(!pipeline.resize(UINT32_MAX, 64));
    CHECK(pipeline.available() && pipeline.stats().width == 96);
    CHECK(pipeline.resize(48, 32));
    CHECK(pipeline.render(eye, target, 48.0f, full));
    CHECK(pipeline.stats().cpu_readback_bytes == 0);
    std::vector<uint8_t> resized;
    CHECK(pipeline.capturePixels(resized));
    CHECK(resized.size() == (size_t)48 * 32 * 4);
    CHECK(pipeline.outputTexture()->width() == 48);
    CHECK(pipeline.outputTexture()->height() == 32);
}

TEST(hybrid_rhi, offline_baker_roundtrip_and_corruption_rejection)
{
    std::vector<MeshData> meshes = {Procedural::makeBox(2, 2, 2)};
    std::vector<RT::HybridInstanceDesc> instances(2);
    instances[0].userData = 10;
    instances[1].transform[3] = 4.0f;
    instances[1].userData = 20;
    std::vector<uint8_t> binary;
    RT::HybridBakeReport report;
    std::string error;
    CHECK(RT::HybridBaker::bake(meshes, instances, binary, &report, &error));
    CHECK(report.meshCount == 1);
    CHECK(report.instanceCount == 2);
    CHECK(report.triangleCount == 12);
    CHECK(report.byteCount == binary.size());
    RT::BakedScene scene;
    CHECK(scene.importBinary(binary, &error));
    CHECK(scene.valid());
    size_t probes = 0;
    CHECK(scene.verify(&error, &probes));
    CHECK(probes > 0);
    RT::Hit hit;
    CHECK(scene.tlas().rayCast(RT::Ray(Math::Vec3(0, 0, 5), Math::Vec3(0, 0, -1)), hit));
    CHECK_NEAR(hit.t, 4.0, 1e-4);
    CHECK(scene.tlas().rayCast(RT::Ray(Math::Vec3(4, 0, 5), Math::Vec3(0, 0, -1)), hit));
    CHECK_NEAR(hit.t, 4.0, 1e-4);
    std::vector<uint8_t> roundtrip;
    CHECK(scene.exportBinary(roundtrip, nullptr, &error));
    CHECK(roundtrip == binary);
    std::vector<uint8_t> corrupted = binary;
    corrupted[40] ^= 0x5a;
    CHECK(!scene.importBinary(corrupted, &error));
    CHECK(scene.valid());
    CHECK(scene.verify(&error));
    corrupted = binary;
    corrupted.resize(binary.size() / 2);
    CHECK(!scene.importBinary(corrupted, &error));
}

TEST(hybrid_scheduler, rejects_cycles_and_synchronous_deferred_readback)
{
    RHI::HybridScheduler scheduler;
    RHI::PassDesc a;
    a.name = "A";
    a.dependencies = {"B"};
    RHI::PassDesc b;
    b.name = "B";
    b.dependencies = {"A"};
    auto *ca = scheduler.addPass(a);
    auto *cb = scheduler.addPass(b);
    CHECK(ca && cb);
    ca->begin(RHI::CommandBufferUsage::RenderFrame);
    ca->end();
    cb->begin(RHI::CommandBufferUsage::RenderFrame);
    cb->end();
    CHECK(!scheduler.compile());
    CHECK(std::strstr(scheduler.lastError(), "cycle") != nullptr);

    RHI::DeferredRHICommandBuffer deferred;
    deferred.begin(RHI::CommandBufferUsage::RenderFrame);
    CHECK(!deferred.readImagePixels(nullptr, 0, 0, nullptr, 0));
    deferred.end();
    CHECK(!deferred.valid());
}

TEST_GPU(hybrid_scheduler, threaded_deferred_recording_and_dependency_playback)
{
    gpu_test::TestEngine te;
    if (!te.init(32, 32, false, false)) { CHECK(false); return; }
    RHI::RHIDevice *device = te.engine.device();
    std::vector<uint32_t> source(16);
    for (uint32_t i = 0; i < source.size(); ++i) source[i] = 100 + i;
    RHI::BufferDesc src_desc;
    src_desc.size = source.size() * sizeof(uint32_t);
    src_desc.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage |
                     (uint32_t)RHI::BufferUsageFlagBits::TransferSrc;
    src_desc.memory_usage = RHI::MemoryUsage::CpuToGpu;
    src_desc.initial_data = source.data();
    src_desc.initial_data_size = src_desc.size;
    src_desc.name = "scheduler.source";
    RHI::RHIBuffer *src = device->createBuffer(src_desc);
    RHI::BufferDesc mid_desc = src_desc;
    mid_desc.initial_data = nullptr;
    mid_desc.initial_data_size = 0;
    mid_desc.memory_usage = RHI::MemoryUsage::GpuOnly;
    mid_desc.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage |
                     (uint32_t)RHI::BufferUsageFlagBits::TransferSrc |
                     (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
    mid_desc.name = "scheduler.mid";
    RHI::RHIBuffer *mid = device->createBuffer(mid_desc);
    RHI::BufferDesc dst_desc = mid_desc;
    dst_desc.memory_usage = RHI::MemoryUsage::GpuToCpu;
    dst_desc.usage = (uint32_t)RHI::BufferUsageFlagBits::Storage |
                     (uint32_t)RHI::BufferUsageFlagBits::TransferDst;
    dst_desc.name = "scheduler.dst";
    RHI::RHIBuffer *dst = device->createBuffer(dst_desc);
    CHECK(src && mid && dst);
    if (!src || !mid || !dst) return;

    RHI::HybridScheduler scheduler(device->rayTracing());
    RHI::PassDesc consume_desc;
    consume_desc.name = "consume";
    consume_desc.queue = RHI::RHIQueueClass::Graphics;
    consume_desc.dependencies = {"produce"};
    consume_desc.read_buffers = {{mid, RHI::BufferAccess::TransferRead}};
    consume_desc.write_buffers = {{dst, RHI::BufferAccess::TransferWrite}};
    RHI::PassDesc produce_desc;
    produce_desc.name = "produce";
    produce_desc.queue = RHI::RHIQueueClass::Compute;
    produce_desc.read_buffers = {{src, RHI::BufferAccess::TransferRead}};
    produce_desc.write_buffers = {{mid, RHI::BufferAccess::TransferWrite}};
    auto *consume = scheduler.addPass(consume_desc);
    auto *produce = scheduler.addPass(produce_desc);
    CHECK(consume && produce);
    std::thread consume_thread([&]()
    {
        consume->begin(RHI::CommandBufferUsage::RenderFrame);
        consume->copyBufferToBuffer(mid, 0, dst, 0, src_desc.size);
        consume->end();
    });
    std::thread produce_thread([&]()
    {
        produce->begin(RHI::CommandBufferUsage::RenderFrame);
        produce->copyBufferToBuffer(src, 0, mid, 0, src_desc.size);
        produce->end();
    });
    consume_thread.join();
    produce_thread.join();
    CHECK(consume->valid());
    CHECK(produce->valid());
    CHECK(scheduler.compile());
    CHECK(scheduler.executionOrder().size() == 2);
    CHECK(scheduler.executionOrder()[0] == "produce");
    CHECK(scheduler.executionOrder()[1] == "consume");
    device->submitImmediate([](RHI::RHICommandBuffer *cmd, void *user)
                            { static_cast<RHI::HybridScheduler *>(user)->execute(cmd); }, &scheduler);
    CHECK(scheduler.stats().executed_pass_count == 2);
    CHECK(scheduler.stats().serial_physical_queue_fallback);
    CHECK(scheduler.stats().automatic_buffer_barrier_count > 0);
    void *mapped = dst->map(0, src_desc.size);
    CHECK(mapped != nullptr);
    if (mapped)
    {
        std::vector<uint32_t> result(source.size());
        std::memcpy(result.data(), mapped, src_desc.size);
        CHECK(result == source);
        dst->unmap();
    }
    scheduler.clear();
    device->destroyBuffer(src);
    device->destroyBuffer(mid);
    device->destroyBuffer(dst);
}

TEST_GPU(hybrid_rhi, native_inline_query_build_compact_and_refit)
{
    gpu_test::TestEngine te;
    if (!te.init(64, 64, false, false)) { CHECK(false); return; }
    auto *rt = te.engine.device()->rayTracing();
    if (!rt->capabilities().inline_ray_query) SKIP("native inline queries unavailable on this adapter");
    const auto &device = te.engine.device()->info();
    const auto &caps = rt->capabilities();
    if (device.backend == RHI::BackendType::Vulkan && device.probes.vulkan_query_only)
    {
        CHECK(device.probes.vulkan_enabled.query && !device.probes.vulkan_enabled.pipeline);
        CHECK(!caps.trace_rays && !caps.ray_queue && caps.max_recursion_depth == 0);
        CHECK(rt->CreateRayTracingPipeline({}) == nullptr);
        CHECK(std::strstr(rt->lastError(), "TraceRays pipeline unavailable") != nullptr);
        CHECK(rt->CreateShaderBindingTablePool(nullptr, 1) == nullptr);
        CHECK(std::strstr(rt->lastError(), "TraceRays pipeline unavailable") != nullptr);
        CHECK(!rt->TraceRay(nullptr, nullptr, nullptr, {}));
        CHECK(std::strstr(rt->lastError(), "TraceRays pipeline unavailable") != nullptr);
        CHECK(!rt->RayQueue(nullptr, nullptr, nullptr, {}));
        CHECK(std::strstr(rt->lastError(), "TraceRays pipeline unavailable") != nullptr);
    }
    auto &scene = te.engine.render().scene();
    const auto index = scene.uploadHybridMesh(Procedural::makeBox(1, 1, 1), "native_query_box");
    CHECK(scene.buildHybridBLAS(index));
    auto *gpu = scene.mesh(index);
    CHECK(gpu && gpu->blas && gpu->blas->ready());
    if (!gpu || !gpu->blas) return;
    CHECK(gpu->blas->sharedVertexBuffer() == gpu->vertex_buffer);
    CHECK(rt->CompactAccelStructure(nullptr, gpu->blas));
    CHECK(gpu->blas->compacted());
    RHI::AccelerationStructureInstance inst;
    inst.blas = gpu->blas;
    RHI::AccelerationStructureDesc desc;
    desc.type = RHI::AccelerationStructureType::TopLevel;
    desc.flags = (uint32_t)RHI::AccelerationStructureBuildFlagBits::AllowUpdate;
    desc.instances = &inst;
    desc.instance_count = 1;
    auto *tlas = rt->CreateAccelerationStructure(desc);
    CHECK(tlas != nullptr);
    if (!tlas) return;
    const auto ticket = rt->BuildAccelStructureAsync(tlas);
    CHECK(ticket && rt->WaitForBuild(ticket));
    CHECK(tlas->ready());
    const auto revision = tlas->buildRevision();
    inst.transform[3] = 1.5f;
    CHECK(rt->UpdateTLAS(nullptr, tlas, &inst, 1));
    CHECK(tlas->buildRevision() > revision);
    rt->DestroyAccelerationStructure(tlas);
}
