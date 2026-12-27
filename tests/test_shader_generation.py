#!/usr/bin/env python3
"""Shader generation and backend stripping tests. No GPU or project build required."""
import hashlib
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCRIPT = os.path.join(ROOT, "scripts", "build_shaders.py")
GLSLANG = shutil.which("glslangValidator")
SPIRV_CROSS = shutil.which("spirv-cross")
VALID = "layout(location=0) in vec3 p;\nvoid main(){ gl_Position=vec4(p,1.0); }\n"
CXX = shutil.which("c++") or shutil.which("clang++")


def digest(path):
    with open(path, "rb") as handle:
        return hashlib.sha256(handle.read()).hexdigest()


@unittest.skipUnless(GLSLANG, "glslangValidator is required")
class ShaderGenerationTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="genesis_shader_test_")
        self.shaders = os.path.join(self.temp.name, "shaders")
        self.out = os.path.join(self.temp.name, "out")
        os.makedirs(self.shaders)
        os.makedirs(self.out)
        for name in ("genesis_shaders_generated.cpp", "genesis_shaders_generated.h", "keep.spv"):
            path = os.path.join(self.out, name)
            with open(path, "wb") as handle:
                handle.write(("known-good-" + name).encode())

    def tearDown(self):
        self.temp.cleanup()

    def snapshot(self):
        return {name: digest(os.path.join(self.out, name)) for name in os.listdir(self.out)}

    def run_generator(self, *extra):
        return subprocess.run(
            ["python3", SCRIPT, "--shader-dir", self.shaders, "--out-dir", self.out,
             "--glslang", GLSLANG, "--no-wgsl", *extra],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, check=False)

    def test_missing_required_msl_tool_preserves_everything(self):
        before = self.snapshot()
        with open(os.path.join(self.shaders, "a.vert"), "w") as handle:
            handle.write(VALID)
        result = self.run_generator("--require-msl", "--spirv-cross", "/definitely/not/spirv-cross")
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(self.snapshot(), before)

    @unittest.skipUnless(SPIRV_CROSS, "spirv-cross is required")
    def test_late_compile_failure_is_atomic(self):
        with open(os.path.join(self.shaders, "a.vert"), "w") as handle:
            handle.write(VALID)
        with open(os.path.join(self.shaders, "z.vert"), "w") as handle:
            handle.write("this is deliberately not GLSL\n")
        before = self.snapshot()
        result = self.run_generator("--require-msl", "--spirv-cross", SPIRV_CROSS)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(self.snapshot(), before)

    @unittest.skipUnless(SPIRV_CROSS, "spirv-cross is required")
    def test_success_contains_real_msl(self):
        with open(os.path.join(self.shaders, "a.vert"), "w") as handle:
            handle.write(VALID)
        result = self.run_generator("--require-msl", "--spirv-cross", SPIRV_CROSS)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        with open(os.path.join(self.out, "genesis_shaders_generated.cpp")) as handle:
            registry = handle.read()
        self.assertIn("a_vert_msl", registry)
        self.assertIn("ShaderBinary{\"a.vert\"", registry)
        self.assertIn("GS_MSL(a_vert_msl, a_vert_msl_size)", registry)
        self.assertIn("GS_WGSL(nullptr, 0)", registry)


@unittest.skipUnless(CXX, "A host C++ compiler is required")
class ShaderPayloadTests(unittest.TestCase):
    def test_registered_payloads_by_backend(self):
        generated = Path(ROOT) / "src/genesis/renderer/shaders/generated"
        # Exercise the committed registry without relying on linker dead stripping.
        probe = r"""
#include "genesis_shaders_generated.h"
#include <cassert>
using namespace Genesis::Shaders;
int main() {
    assert(shaderCount() && !shaderAt(shaderCount()));
    for (size_t i = 0; i < shaderCount(); ++i) {
        const auto *s = shaderAt(i);
        assert(s && s == findShader(s->name));
        assert(bool(s->glsl) == bool(s->glsl_size));
        assert(bool(s->spirv) == bool(s->spirv_words));
        assert(bool(s->msl) == bool(s->msl_size));
        assert(bool(s->wgsl) == bool(s->wgsl_size));
        unsigned mask = !!s->glsl | (!!s->spirv << 1) | (!!s->msl << 2) | (!!s->wgsl << 3);
        assert(mask == EXPECT_MASK);
    }
}
"""
        with tempfile.TemporaryDirectory(prefix="genesis_shader_payloads_") as folder:
            main = Path(folder) / "probe.cpp"
            main.write_text(probe, encoding="utf-8")
            exe = Path(folder) / "probe"
            for backend, mask in (("OPENGL", 1), ("VULKAN", 2), ("METAL", 4), ("WEBGPU", 10), (None, 15)):
                with self.subTest(backend=backend or "strip off"):
                    flags = ["-DGENESIS_RHI_" + (backend or "METAL") + "=1"]
                    if backend:
                        flags.append("-DGENESIS_STRIP_UNUSED_SHADER_VARIANTS=1")
                    subprocess.run([CXX, "-std=c++17", "-O0", *flags, f"-DEXPECT_MASK={mask}",
                                    "-I", generated, generated / "genesis_shaders_generated.cpp",
                                    main, "-o", exe], check=True)
                    subprocess.run([exe], check=True)


if __name__ == "__main__":
    unittest.main(verbosity=2)
