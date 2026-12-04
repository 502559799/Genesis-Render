/*
 * genesis_hybrid_bake - offline CPU software BVH scene packager
 *
 *   genesis_hybrid_bake [--verify] INPUT.(glb|gltf|fbx|obj) OUTPUT.gshyb
 */
#include "resource/resource_types.hpp"
#include "rt/hybrid_baker.hpp"

#include <chrono>
#include <exception>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace
{
    using Clock = std::chrono::steady_clock;

    void usage(std::ostream &stream)
    {
        stream << "Usage: genesis_hybrid_bake [--verify] INPUT.(glb|gltf|fbx|obj) OUTPUT.gshyb\n"
               << "  Builds one software BLAS per mesh and one identity instance per mesh.\n"
               << "  --verify imports the image, runs fixed TLAS probes, and checks deterministic re-export\n"
               << "           before atomically publishing OUTPUT.gshyb.\n";
    }

    double elapsedMilliseconds(Clock::time_point start)
    {
        return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    }

    void printReport(const Genesis::RT::HybridBakeReport &report)
    {
        std::cout << std::fixed << std::setprecision(3)
                  << "meshes=" << report.meshCount
                  << " instances=" << report.instanceCount
                  << " vertices=" << report.vertexCount
                  << " triangles=" << report.triangleCount
                  << " blas_nodes=" << report.blasNodeCount
                  << " tlas_nodes=" << report.tlasNodeCount
                  << " nodes=" << report.nodeCount
                  << " bytes=" << report.byteCount
                  << " bake_ms=" << report.elapsedMilliseconds
                  << " hash=" << report.hashString() << '\n';
    }
}

int main(int argc, char **argv)
{
    const Clock::time_point totalStart = Clock::now();
    bool verify = false;
    std::vector<std::string> arguments;
    for (int i = 1; i < argc; ++i)
    {
        const std::string argument = argv[i];
        if (argument == "--help" || argument == "-h")
        {
            usage(std::cout);
            return 0;
        }
        if (argument == "--verify")
        {
            verify = true;
            continue;
        }
        if (argument.size() >= 2 && argument[0] == '-' && argument[1] == '-')
        {
            std::cerr << "error: unknown option: " << argument << '\n';
            usage(std::cerr);
            return 2;
        }
        arguments.push_back(argument);
    }
    if (arguments.size() != 2)
    {
        usage(std::cerr);
        return 2;
    }

    const std::string &input = arguments[0];
    const std::string &output = arguments[1];
    if (Genesis::ResourceIO::pathExtension(output) != "gshyb")
    {
        std::cerr << "error: output must have the .gshyb extension\n";
        return 2;
    }

    try
    {
        std::shared_ptr<Genesis::ModelData> model = Genesis::ResourceIO::loadModel(input);
        if (!model)
        {
            std::cerr << "error: failed to load model: " << input << '\n';
            return 1;
        }

        std::vector<Genesis::RT::HybridInstanceDesc> instances(model->meshes.size());
        for (size_t i = 0; i < instances.size(); ++i) instances[i].meshIndex = uint32_t(i);

        std::vector<uint8_t> image;
        Genesis::RT::HybridBakeReport report;
        std::string error;
        if (!Genesis::RT::HybridBaker::bake(model->meshes, instances, image, &report, &error))
        {
            std::cerr << "error: hybrid bake failed: " << error << '\n';
            return 1;
        }

        if (verify)
        {
            const Clock::time_point verifyStart = Clock::now();
            Genesis::RT::BakedScene scene;
            if (!scene.importBinary(image, &error))
            {
                std::cerr << "error: verification import failed: " << error << '\n';
                return 1;
            }
            size_t probeCount = 0;
            if (!scene.verify(&error, &probeCount))
            {
                std::cerr << "error: verification self-check failed: " << error << '\n';
                return 1;
            }
            std::vector<uint8_t> roundTrip;
            Genesis::RT::HybridBakeReport importReport;
            if (!scene.exportBinary(roundTrip, &importReport, &error))
            {
                std::cerr << "error: verification re-export failed: " << error << '\n';
                return 1;
            }
            if (roundTrip != image || importReport.hash != report.hash ||
                importReport.vertexCount != report.vertexCount ||
                importReport.triangleCount != report.triangleCount ||
                importReport.nodeCount != report.nodeCount)
            {
                std::cerr << "error: verification found a non-deterministic or inconsistent package\n";
                return 1;
            }
            std::cout << std::fixed << std::setprecision(3)
                      << "verify=ok probes=" << probeCount
                      << " verify_ms=" << elapsedMilliseconds(verifyStart) << '\n';
        }

        if (!Genesis::RT::HybridBaker::writeBinaryAtomically(output, image, &error))
        {
            std::cerr << "error: cannot publish output: " << error << '\n';
            return 1;
        }
        printReport(report);
        std::cout << std::fixed << std::setprecision(3)
                  << "output=" << output
                  << " total_ms=" << elapsedMilliseconds(totalStart) << '\n';
        return 0;
    }
    catch (const std::exception &exception)
    {
        std::cerr << "error: " << exception.what() << '\n';
        return 1;
    }
}
