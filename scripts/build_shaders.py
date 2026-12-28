#!/usr/bin/env python3
"""
Genesis Render - shader build script.

One GLSL source, two backends.

The engine keeps a single GLSL source per shader stage in
    src/genesis/renderer/shaders/**/*.{vert,frag,comp}

Sources use the dialect macros from
    src/genesis/renderer/shaders/common/genesis_shader.h

so that the same file can express Vulkan-style `layout(set=,binding=)`
qualifiers and plain OpenGL uniforms.  This script:

  1. inlines `#include "..."` directives (recursively),
  2. emits the OpenGL variant  (GLSL 410, `#define GENESIS_GLSL 1`)  as a C string,
  3. emits the Vulkan variant  (GLSL 450, `#define GENESIS_VK 1`)     and compiles it
     to SPIR-V with glslangValidator (or glslc) as a uint32_t array,
  4. writes a registry header + source pair into
        src/genesis/renderer/shaders/generated/
     which are committed to the repository so that the engine can be built on a
     machine that has neither Python nor the Vulkan SDK installed.

Usage:
    python3 scripts/build_shaders.py [--shader-dir DIR] [--out-dir DIR]
                                     [--glslang PATH] [--gl-only] [--check]
                                     [--require-msl] [--require-wgsl]
"""

import argparse
import atexit
import os
import shutil
import tempfile
import re
import subprocess
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(SCRIPT_DIR)
DEFAULT_SHADER_DIR = os.path.join(REPO_ROOT, "src", "genesis", "renderer", "shaders")
DEFAULT_OUT_DIR = os.path.join(DEFAULT_SHADER_DIR, "generated")

INCLUDE_RE = re.compile(r'^\s*#\s*include\s+"([^"]+)"\s*$')
STAGE_EXTENSIONS = (".vert", ".frag", ".comp", ".geom")


def fail(msg):
    sys.stderr.write("[build_shaders] ERROR: %s\n" % msg)
    sys.exit(1)


def read_file(path):
    with open(path, "r", encoding="utf-8") as f:
        return f.read()


def inline_includes(path, shader_dir, seen=None, depth=0):
    """Recursively replace #include "..." with the file content."""
    if seen is None:
        seen = set()
    real = os.path.realpath(path)
    if real in seen:
        return ""  # include guard semantics
    seen.add(real)
    if depth > 16:
        fail("include depth exceeded while processing %s" % path)

    text = read_file(path)
    base_dir = os.path.dirname(path)
    out_lines = []
    for line in text.split("\n"):
        m = INCLUDE_RE.match(line)
        if m:
            inc = m.group(1)
            candidates = [os.path.join(base_dir, inc), os.path.join(shader_dir, inc)]
            target = None
            for c in candidates:
                if os.path.isfile(c):
                    target = c
                    break
            if target is None:
                fail("cannot resolve #include \"%s\" from %s" % (inc, path))
            out_lines.append("// ---- begin %s ----" % inc)
            out_lines.append(inline_includes(target, shader_dir, seen, depth + 1))
            out_lines.append("// ---- end %s ----" % line.strip())
        else:
            out_lines.append(line)
    return "\n".join(out_lines)


EXTRA_DEFINES = os.environ.get("GENESIS_SHADER_DEFINES", "")


def build_variant(source_path, shader_dir, dialect):
    """dialect: 'gl', 'vk', 'msl' or 'wgsl' (VK-style bindings, push->UBO3)."""
    body = inline_includes(source_path, shader_dir)
    if dialect == "vk":
        header = "#version 450\n#define GENESIS_VK 1\n"
    elif dialect == "wgsl":
        # Same explicit set/binding tables as Vulkan, but GS_PUSH lowers to a
        # normal UBO at set=3/binding=0 (portable WebGPU has no push constants).
        header = "#version 450\n#define GENESIS_WGSL 1\n"
    elif dialect == "msl":
        header = "#version 450\n#define GENESIS_MSL 1\n"
    elif source_path.endswith(".comp") or "#define GS_REQUIRES_GL430 1" in body:
        # Compute and vertex shaders consuming compute storage need GL 4.3.
        header = "#version 430\n#define GENESIS_GLSL 1\n"
    else:
        header = "#version 410\n#define GENESIS_GLSL 1\n"
    if EXTRA_DEFINES:
        header += "".join("#define %s 1\n" % d for d in EXTRA_DEFINES.split())
    return header + body


def c_string_literal(text):
    """Emit a C string literal, chunked so that no single literal is absurd."""
    chunks = []
    # Escape and split into ~120 char pieces for compiler friendliness.
    escaped = []
    for ch in text:
        if ch == "\\":
            escaped.append("\\\\")
        elif ch == '"':
            escaped.append('\\"')
        elif ch == "\n":
            escaped.append("\\n\"\n    \"")
        elif ch == "\t":
            escaped.append("\\t")
        elif ord(ch) < 32:
            escaped.append("\\x%02x" % ord(ch))
        else:
            escaped.append(ch)
    chunks.append('"' + "".join(escaped) + '"')
    return "\n    ".join(chunks)


def c_byte_array(words):
    lines = []
    for i in range(0, len(words), 8):
        lines.append("    " + ", ".join("0x%08xu" % w for w in words[i:i + 8]) + ",")
    return "\n".join(lines)


def find_glslang(explicit):
    if explicit:
        if os.path.isfile(explicit) and os.access(explicit, os.X_OK):
            return explicit, None
        fail("glslang compiler not found at %s" % explicit)
    for name in ("glslangValidator", "glslang", "glslc"):
        for directory in os.environ.get("PATH", "").split(os.pathsep):
            candidate = os.path.join(directory, name)
            if os.path.isfile(candidate) and os.access(candidate, os.X_OK):
                return candidate, ("glslc" if name == "glslc" else None)
    # Common Vulkan SDK locations
    for candidate in (
        os.path.expandvars("$VULKAN_SDK/bin/glslangValidator"),
        "/usr/local/bin/glslangValidator",
        "/usr/bin/glslangValidator",
    ):
        if os.path.isfile(candidate) and os.access(candidate, os.X_OK):
            return candidate, None
    return None, None


GLSLANG_STAGE = {"vert": "vert", "frag": "frag", "comp": "comp", "geom": "geom"}


def validate_glsl(glslang, source_text, stage):
    """Syntax/semantic check of the OpenGL (4.10) variant."""
    if "glslc" in os.path.basename(glslang):
        return True, ""
    tmp = os.path.join(tempfile.gettempdir(), "genesis_gl_check.%s" % GLSLANG_STAGE.get(stage, "vert"))
    with open(tmp, "w", encoding="utf-8") as f:
        f.write(source_text)
    try:
        # Plain invocation: compile + link check only, no SPIR-V output.
        # (Using -G/--target-env opengl would additionally demand explicit
        # layout(binding=) qualifiers, which the GL dialect intentionally omits.)
        proc = subprocess.run([glslang, tmp], capture_output=True, text=True)
        return proc.returncode == 0, (proc.stdout + proc.stderr)
    finally:
        if os.path.isfile(tmp):
            os.remove(tmp)
        for junk in (tmp + ".spv", "glslangValidator.out.spv"):
            if os.path.isfile(junk):
                os.remove(junk)


def compile_spirv(glslang, mode, source_text, out_spv, stage):
    # glslangValidator infers the stage from the file extension, so the temp
    # file must carry the real stage suffix (.vert/.frag/.comp).
    suffix = GLSLANG_STAGE.get(stage, "vert")
    tmp = "%s.%s" % (out_spv, suffix)
    with open(tmp, "w", encoding="utf-8") as f:
        f.write(source_text)
    try:
        if mode == "glslc":
            cmd = [glslang, "-mfmt=num", "-o", out_spv, tmp]
        else:
            cmd = [glslang, "-V", "--target-env", "vulkan1.1", "-S", suffix, "-o", out_spv, tmp]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        if proc.returncode != 0:
            sys.stderr.write(proc.stdout)
            sys.stderr.write(proc.stderr)
            fail("SPIR-V compilation failed for %s" % out_spv)
        if mode == "glslc" and os.path.isfile(out_spv + ".num"):
            os.replace(out_spv + ".num", out_spv)
    finally:
        if os.path.isfile(tmp):
            os.remove(tmp)


def find_spirv_cross(explicit):
    if explicit:
        if os.path.isfile(explicit) and os.access(explicit, os.X_OK):
            return explicit
        fail("spirv-cross not found at %s" % explicit)
    for directory in os.environ.get("PATH", "").split(os.pathsep):
        candidate = os.path.join(directory, "spirv-cross")
        if os.path.isfile(candidate) and os.access(candidate, os.X_OK):
            return candidate
    for candidate in (os.path.expandvars("$VULKAN_SDK/bin/spirv-cross"), "/usr/local/bin/spirv-cross"):
        if os.path.isfile(candidate) and os.access(candidate, os.X_OK):
            return candidate
    return None


def find_naga(explicit):
    """Locate the naga-cli SPIR-V -> WGSL translator."""
    if explicit:
        if os.path.isfile(explicit) and os.access(explicit, os.X_OK):
            return explicit
        fail("naga not found at %s" % explicit)
    env = os.environ.get("NAGA") or os.environ.get("NAGA_BIN")
    if env and os.path.isfile(env):
        return env
    found = shutil.which("naga")
    if found:
        return found
    exe = "naga.exe" if os.name == "nt" else "naga"
    candidates = []
    if os.environ.get("CARGO_HOME"):
        candidates.append(os.path.join(os.environ["CARGO_HOME"], "bin", exe))
    candidates += [
        os.path.expanduser("~/.cargo/bin/" + exe),
        # Workspace toolchain layout used by Genesis CI/dev containers:
        #   <workspace>/toolchain/cargo/bin/naga, repo at <workspace>/Genesis/Genesis-Render
        os.path.join(REPO_ROOT, "..", "..", "toolchain", "cargo", "bin", exe),
        os.path.join(REPO_ROOT, "..", "toolchain", "cargo", "bin", exe),
        "/mnt/tos/workspace/toolchain/cargo/bin/" + exe,
        os.path.join(REPO_ROOT, "..", "deps", "naga", "bin", exe),
        os.path.join(REPO_ROOT, "..", "deps", "naga", exe),
    ]
    for c in candidates:
        c = os.path.abspath(c)
        if os.path.isfile(c) and os.access(c, os.X_OK):
            return c
    return None


def find_host_cxx(explicit):
    """Find a native (not Emscripten) C++ compiler for the offline SPIR-V tool."""
    if explicit:
        return explicit if os.path.isfile(explicit) else None
    env = os.environ.get("GENESIS_HOST_CXX") or os.environ.get("HOSTCXX")
    if env and not os.path.basename(env).startswith("em"):
        return env
    for name in ("g++", "clang++", "c++", "cxx"):
        path = shutil.which(name)
        if path and not os.path.basename(path).startswith("em"):
            return path
    for c in ("/usr/bin/g++", "/usr/local/bin/g++", "/usr/bin/clang++", "/usr/bin/c++"):
        if os.path.isfile(c):
            return c
    return None


def ensure_spirv_tool(host_cxx, out_dir):
    """Compiles the standalone combined-sampler splitter / Y-flip host tool."""
    src = os.path.join(REPO_ROOT, "src", "genesis", "rhi", "webgpu", "webgpu_spirv.cpp")
    if not os.path.isfile(src) or not host_cxx:
        return None
    tool_dir = os.path.join(out_dir, ".host-tools")
    os.makedirs(tool_dir, exist_ok=True)
    exe_name = "gs_spirv_tool.exe" if os.name == "nt" else "gs_spirv_tool"
    tool = os.path.join(tool_dir, exe_name)
    if os.path.isfile(tool) and os.path.getmtime(tool) >= os.path.getmtime(src):
        return tool
    inc = os.path.join(REPO_ROOT, "src", "genesis")
    cmd = [host_cxx, "-std=c++17", "-O2", "-DGENESIS_SPIRV_TOOL_HOST",
           "-I", inc, src, "-o", tool]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0 or not os.path.isfile(tool):
        sys.stderr.write(proc.stdout + proc.stderr)
        sys.stderr.write("[build_shaders] WARNING: failed to build offline SPIR-V tool; "
                         "WGSL variants will be skipped\n")
        return None
    return tool


def compile_wgsl(glslang, mode, spirv_tool, naga, source_text, stage, scratch_dir, ident):
    """GLSL(WGSL dialect) -> SPIR-V -> split/flip -> naga -> WGSL text."""
    raw_spv = os.path.join(scratch_dir, ident + ".wgsl.spv")
    compile_spirv(glslang, mode, source_text, raw_spv, stage)
    cooked_spv = os.path.join(scratch_dir, ident + ".cooked.spv")
    flip = "1" if stage == "vert" else "0"
    proc = subprocess.run([spirv_tool, raw_spv, cooked_spv, flip],
                          capture_output=True, text=True)
    if proc.returncode != 0 or not os.path.isfile(cooked_spv):
        sys.stderr.write(proc.stdout + proc.stderr)
        fail("offline SPIR-V transform failed for %s" % ident)
    wgsl_path = os.path.join(scratch_dir, ident + ".wgsl")
    # naga infers front/back ends from extensions (.spv binary -> .wgsl text).
    # Keep coordinate space unchanged because spirv_tool already flipped gl_Position.y once.
    cmd = [naga, "--keep-coordinate-space", cooked_spv, wgsl_path]
    nproc = subprocess.run(cmd, capture_output=True, text=True)
    if nproc.returncode != 0 or not os.path.isfile(wgsl_path):
        sys.stderr.write(nproc.stdout + nproc.stderr)
        fail("naga SPIR-V -> WGSL failed for %s" % ident)
    return read_file(wgsl_path)


def compile_msl(glslang, mode, spirv_cross, source_text, stage, scratch_base):
    """GLSL (MSL dialect) -> SPIR-V -> Metal Shading Language 2.1.

    --msl-decoration-binding turns the flattened `binding = set*8+binding`
    decorations into the [[buffer]]/[[texture]]/[[sampler]] slots and
    --flip-vert-y makes Metal rasterise NDC y=-1 into row 0, which is the
    orientation the OpenGL and Vulkan backends use natively.
    """
    spv = scratch_base + ".msl.spv"
    compile_spirv(glslang, mode, source_text, spv, stage)
    out = scratch_base + ".metal"
    cmd = [spirv_cross, spv, "--msl", "--msl-version", "20100", "--msl-decoration-binding", "--output", out]
    if stage == "vert":
        cmd.insert(3, "--flip-vert-y")
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if os.path.isfile(spv):
        os.remove(spv)
    if proc.returncode != 0:
        sys.stderr.write(proc.stdout)
        sys.stderr.write(proc.stderr)
        fail("SPIRV-Cross MSL translation failed for %s" % scratch_base)
    if not os.path.isfile(out):
        fail("SPIRV-Cross reported success but did not create MSL output for %s" % scratch_base)
    text = read_file(out)
    if not text.strip():
        fail("SPIRV-Cross produced empty MSL output for %s" % scratch_base)
    return text, out


def spv_words(path):
    import struct
    with open(path, "rb") as f:
        data = f.read()
    if len(data) % 4 != 0:
        fail("SPIR-V file %s is not a multiple of 4 bytes" % path)
    return list(struct.unpack("<%dI" % (len(data) // 4), data))


def identifier_for(rel_path):
    name = rel_path.replace(os.sep, "_").replace("/", "_")
    name = re.sub(r"[^A-Za-z0-9_]", "_", name)
    if name and name[0].isdigit():
        name = "_" + name
    return name


def main():
    parser = argparse.ArgumentParser(description="Genesis shader build script")
    parser.add_argument("--shader-dir", default=DEFAULT_SHADER_DIR)
    parser.add_argument("--out-dir", default=DEFAULT_OUT_DIR)
    parser.add_argument("--glslang", default=None, help="path to glslangValidator / glslc")
    parser.add_argument("--spirv-cross", default=None, help="path to spirv-cross (MSL generation)")
    parser.add_argument("--no-msl", action="store_true", help="skip Metal Shading Language generation")
    parser.add_argument("--require-msl", action="store_true",
                        help="fail unless every shader has a non-empty MSL variant")
    parser.add_argument("--naga", default=None, help="path to naga-cli (SPIR-V -> WGSL)")
    parser.add_argument("--host-cxx", default=None, help="native C++ compiler for the offline SPIR-V transform tool")
    parser.add_argument("--no-wgsl", action="store_true", help="skip WGSL generation (Dawn / Emscripten)")
    parser.add_argument("--require-wgsl", action="store_true",
                        help="fail unless every shader has a non-empty WGSL variant")
    parser.add_argument("--gl-only", action="store_true", help="skip SPIR-V generation")
    parser.add_argument("--no-validate", action="store_true", help="skip GLSL 410 validation")
    parser.add_argument("--check", action="store_true", help="verify output is up to date, do not write")
    args = parser.parse_args()
    if args.require_msl and (args.no_msl or args.gl_only):
        fail("--require-msl cannot be combined with --no-msl or --gl-only")
    if args.require_wgsl and (args.no_wgsl or args.gl_only):
        fail("--require-wgsl cannot be combined with --no-wgsl or --gl-only")

    shader_dir = os.path.abspath(args.shader_dir)
    out_dir = os.path.abspath(args.out_dir)
    if not os.path.isdir(shader_dir):
        fail("shader dir not found: %s" % shader_dir)

    sources = []
    for root, dirs, files in os.walk(shader_dir):
        dirs[:] = [d for d in dirs if d not in ("generated",)]
        for f in sorted(files):
            if f.endswith(STAGE_EXTENSIONS):
                full = os.path.join(root, f)
                rel = os.path.relpath(full, shader_dir)
                sources.append((rel, full))
    sources.sort()

    glslang, glslc_mode = (None, None)
    if not args.gl_only:
        glslang, glslc_mode = find_glslang(args.glslang)
        if not glslang and (args.require_msl or args.require_wgsl):
            fail("--require-msl/--require-wgsl requires glslangValidator or glslc")
        if not glslang:
            sys.stderr.write("[build_shaders] WARNING: no glslangValidator/glslc found - generating GLSL only\n")
    spirv_cross = None
    if glslang and not args.no_msl:
        spirv_cross = find_spirv_cross(args.spirv_cross)
        if not spirv_cross and args.require_msl:
            fail("--require-msl requires spirv-cross (install it or pass --spirv-cross)")
        if not spirv_cross:
            sys.stderr.write("[build_shaders] WARNING: no spirv-cross found - the Metal variant is skipped\n")
    elif args.require_msl:
        fail("--require-msl requires glslangValidator or glslc")

    # WGSL (Dawn / Emscripten) toolchain: naga + a host-built copy of the same
    # combined-sampler splitter the runtime uses. Optional without
    # --require-wgsl; strict mode never emits a null WGSL variant.
    naga = None
    spirv_tool = None
    if glslang and not args.no_wgsl and not args.gl_only:
        naga = find_naga(args.naga)
        host_cxx = find_host_cxx(args.host_cxx)
        if not naga and args.require_wgsl:
            fail("--require-wgsl requires naga-cli (install it or pass --naga)")
        if naga and not host_cxx and args.require_wgsl:
            fail("--require-wgsl requires a native C++ compiler (or pass --host-cxx)")
        if naga and host_cxx:
            # Retain the existing host-tool cache; all shader artifacts still
            # go to the staging directory below.
            tool_out_dir = out_dir
            spirv_tool = ensure_spirv_tool(host_cxx, tool_out_dir)
            if not spirv_tool and args.require_wgsl:
                fail("--require-wgsl could not build the offline SPIR-V transform tool")
        if not naga:
            sys.stderr.write("[build_shaders] NOTE: naga not found - WGSL variants skipped "
                             "(install `cargo install naga-cli` or pass --naga)\n")
        elif not spirv_tool:
            sys.stderr.write("[build_shaders] NOTE: host C++ tool unavailable - WGSL variants skipped\n")
    elif args.require_wgsl:
        fail("--require-wgsl requires glslangValidator or glslc")

    # Generate everything beside (never directly in) the committed output
    # directory. Tool failures therefore leave existing registries and
    # per-shader artifacts untouched, including in --check mode.
    stage_parent = os.path.dirname(out_dir)
    os.makedirs(stage_parent, exist_ok=True)
    stage_dir = tempfile.mkdtemp(prefix=".genesis_shaders_", dir=stage_parent)
    atexit.register(shutil.rmtree, stage_dir, ignore_errors=True)
    os.makedirs(out_dir, exist_ok=True)

    header_lines = []
    source_lines = []
    registry_lines = []
    count_vk = 0
    count_gl = 0
    count_msl = 0
    count_wgsl = 0

    header_lines.append("// Generated by scripts/build_shaders.py - DO NOT EDIT")
    header_lines.append("#ifndef __GENESIS_SHADERS_GENERATED_H__")
    header_lines.append("#define __GENESIS_SHADERS_GENERATED_H__")
    header_lines.append("")
    header_lines.append("#include <cstddef>")
    header_lines.append("#include <cstdint>")
    header_lines.append("")
    header_lines.append("namespace Genesis {")
    header_lines.append("namespace Shaders {")
    header_lines.append("")
    header_lines.append("struct ShaderBinary")
    header_lines.append("{")
    header_lines.append("    const char *name;          // e.g. \"pbr/mesh.vert\"")
    header_lines.append("    const char *glsl;          // OpenGL variant source (NUL terminated)")
    header_lines.append("    size_t glsl_size;          // bytes, excluding NUL")
    header_lines.append("    const uint32_t *spirv;     // Vulkan variant, nullptr when unavailable")
    header_lines.append("    size_t spirv_words;        // number of 32-bit words")
    header_lines.append("    const char *msl;           // Metal variant (MSL 2.1, entry main0), nullptr when unavailable")
    header_lines.append("    size_t msl_size;           // bytes, excluding NUL")
    header_lines.append("    const char *wgsl;          // WGSL variant (Dawn / Emscripten), nullptr when unavailable")
    header_lines.append("    size_t wgsl_size;          // bytes, excluding NUL")
    header_lines.append("};")
    header_lines.append("")
    header_lines.append("// Number of shaders baked into the binary.")
    header_lines.append("size_t shaderCount();")
    header_lines.append("const ShaderBinary *shaderAt(size_t index);")
    header_lines.append("// Lookup by relative source path, e.g. \"pbr/mesh.vert\". Returns nullptr when missing.")
    header_lines.append("const ShaderBinary *findShader(const char *name);")
    header_lines.append("")
    header_lines.append("} // namespace Shaders")
    header_lines.append("} // namespace Genesis")
    header_lines.append("")
    header_lines.append("#endif // __GENESIS_SHADERS_GENERATED_H__")

    source_lines.append("// Generated by scripts/build_shaders.py - DO NOT EDIT")
    source_lines.append('#include "genesis_shaders_generated.h"')
    source_lines.append("")
    source_lines.append("#include <cstring>")
    source_lines.append("")
    source_lines.append("namespace Genesis {")
    source_lines.append("namespace Shaders {")
    source_lines.append("namespace {")
    source_lines.append("""// WebGPU also uses SPIR-V for reflection and native shader translation.
#if !defined(GENESIS_STRIP_UNUSED_SHADER_VARIANTS) || GENESIS_RHI_OPENGL
#define GS_KEEP_GLSL 1
#define GS_GLSL(data, length) data, length
#else
#define GS_KEEP_GLSL 0
#define GS_GLSL(data, length) nullptr, 0
#endif
#if !defined(GENESIS_STRIP_UNUSED_SHADER_VARIANTS) || GENESIS_RHI_VULKAN || GENESIS_RHI_WEBGPU
#define GS_KEEP_SPIRV 1
#define GS_SPIRV(data, length) data, length
#else
#define GS_KEEP_SPIRV 0
#define GS_SPIRV(data, length) nullptr, 0
#endif
#if !defined(GENESIS_STRIP_UNUSED_SHADER_VARIANTS) || GENESIS_RHI_METAL
#define GS_KEEP_MSL 1
#define GS_MSL(data, length) data, length
#else
#define GS_KEEP_MSL 0
#define GS_MSL(data, length) nullptr, 0
#endif
#if !defined(GENESIS_STRIP_UNUSED_SHADER_VARIANTS) || GENESIS_RHI_WEBGPU
#define GS_KEEP_WGSL 1
#define GS_WGSL(data, length) data, length
#else
#define GS_KEEP_WGSL 0
#define GS_WGSL(data, length) nullptr, 0
#endif
""")

    for rel, full in sources:
        ident = identifier_for(rel)
        stage = rel.rsplit(".", 1)[-1]

        gl_text = build_variant(full, shader_dir, "gl")
        gl_ident = "%s_glsl" % ident
        if glslang and not args.no_validate:
            ok, log = validate_glsl(glslang, gl_text, stage)
            if not ok:
                sys.stderr.write("[build_shaders] OpenGL(4.10) variant of %s failed:\n%s\n" % (rel, log))
                fail("GLSL 410 validation failed for %s" % rel)
        source_lines.append("#if GS_KEEP_GLSL")
        source_lines.append("// ---- %s (OpenGL 4.10 variant) ----" % rel)
        source_lines.append("static const char %s[] =" % gl_ident)
        source_lines.append("    " + c_string_literal(gl_text) + ";")
        source_lines.append("static const size_t %s_size = %d;" % (gl_ident, len(gl_text.encode("utf-8"))))
        source_lines.append("#endif")
        source_lines.append("")
        count_gl += 1

        vk_ident = "%s_spirv" % ident
        vk_size_ident = "%s_spirv_words" % ident
        if glslang:
            spv_path = os.path.join(stage_dir, ident + ".spv")
            vk_text = build_variant(full, shader_dir, "vk")
            compile_spirv(glslang, glslc_mode, vk_text, spv_path, stage)
            words = spv_words(spv_path)
            source_lines.append("#if GS_KEEP_SPIRV")
            source_lines.append("// ---- %s (SPIR-V, Vulkan 1.1) ----" % rel)
            source_lines.append("static const uint32_t %s[] = {" % vk_ident)
            source_lines.append(c_byte_array(words))
            source_lines.append("};")
            source_lines.append("static const size_t %s = %d;" % (vk_size_ident, len(words)))
            source_lines.append("#endif")
            source_lines.append("")
            count_vk += 1
            msl_ref = "nullptr, 0"
            if spirv_cross:
                msl_text, _ = compile_msl(glslang, glslc_mode, spirv_cross, build_variant(full, shader_dir, "msl"),
                                          stage, os.path.join(stage_dir, ident))
                msl_ident = "%s_msl" % ident
                source_lines.append("#if GS_KEEP_MSL")
                source_lines.append("// ---- %s (Metal Shading Language 2.1, via SPIRV-Cross) ----" % rel)
                source_lines.append("static const char %s[] =" % msl_ident)
                source_lines.append("    " + c_string_literal(msl_text) + ";")
                source_lines.append("static const size_t %s_size = %d;" % (msl_ident, len(msl_text.encode("utf-8"))))
                source_lines.append("#endif")
                source_lines.append("")
                msl_ref = "%s, %s_size" % (msl_ident, msl_ident)
                count_msl += 1

            wgsl_ref = "nullptr, 0"
            if naga and spirv_tool:
                wgsl_dir = tempfile.mkdtemp(prefix="gs_wgsl_")
                try:
                    wgsl_text = compile_wgsl(
                        glslang, glslc_mode, spirv_tool, naga,
                        build_variant(full, shader_dir, "wgsl"),
                        stage, wgsl_dir, ident)
                finally:
                    shutil.rmtree(wgsl_dir, ignore_errors=True)
                if args.require_wgsl and not wgsl_text.strip():
                    fail("--require-wgsl: naga produced empty WGSL for %s" % rel)
                wgsl_ident = "%s_wgsl" % ident
                source_lines.append("#if GS_KEEP_WGSL")
                source_lines.append("// ---- %s (WGSL, Dawn / Emscripten via naga) ----" % rel)
                source_lines.append("static const char %s[] =" % wgsl_ident)
                source_lines.append("    " + c_string_literal(wgsl_text) + ";")
                source_lines.append("static const size_t %s_size = %d;"
                                    % (wgsl_ident, len(wgsl_text.encode("utf-8"))))
                source_lines.append("#endif")
                source_lines.append("")
                wgsl_ref = "%s, %s_size" % (wgsl_ident, wgsl_ident)
                count_wgsl += 1

            registry_lines.append('    ShaderBinary{"%s", GS_GLSL(%s, %s_size), GS_SPIRV(%s, %s), GS_MSL(%s), GS_WGSL(%s)},'
                                  % (rel.replace(os.sep, "/"), gl_ident, gl_ident,
                                     vk_ident, vk_size_ident, msl_ref, wgsl_ref))
        else:
            registry_lines.append('    ShaderBinary{"%s", GS_GLSL(%s, %s_size), nullptr, 0, nullptr, 0, nullptr, 0},'
                                  % (rel.replace(os.sep, "/"), gl_ident, gl_ident))

    source_lines.append("static const ShaderBinary k_shaders[] = {")
    if registry_lines:
        source_lines.append("\n".join(registry_lines))
    source_lines.append("};")
    source_lines.append("")
    source_lines.append("} // namespace")
    source_lines.append("")
    source_lines.append("size_t shaderCount()")
    source_lines.append("{")
    source_lines.append("    return sizeof(k_shaders) / sizeof(k_shaders[0]);")
    source_lines.append("}")
    source_lines.append("")
    source_lines.append("const ShaderBinary *shaderAt(size_t index)")
    source_lines.append("{")
    source_lines.append("    return index < shaderCount() ? &k_shaders[index] : nullptr;")
    source_lines.append("}")
    source_lines.append("")
    source_lines.append("const ShaderBinary *findShader(const char *name)")
    source_lines.append("{")
    source_lines.append("    if (!name) return nullptr;")
    source_lines.append("    for (const ShaderBinary &s : k_shaders)")
    source_lines.append("        if (std::strcmp(s.name, name) == 0) return &s;")
    source_lines.append("    return nullptr;")
    source_lines.append("}")
    source_lines.append("")
    source_lines.append("} // namespace Shaders")
    source_lines.append("} // namespace Genesis")

    header_text = "\n".join(header_lines) + "\n"
    source_text = "\n".join(source_lines) + "\n"

    if args.require_msl and count_msl != len(sources):
        fail("--require-msl: generated MSL for %d of %d shaders" % (count_msl, len(sources)))
    if args.require_wgsl and count_wgsl != len(sources):
        fail("--require-wgsl: generated WGSL for %d of %d shaders" % (count_wgsl, len(sources)))

    header_path = os.path.join(out_dir, "genesis_shaders_generated.h")
    source_path = os.path.join(out_dir, "genesis_shaders_generated.cpp")
    staged_header = os.path.join(stage_dir, "genesis_shaders_generated.h")
    staged_source = os.path.join(stage_dir, "genesis_shaders_generated.cpp")
    for path, text in ((staged_header, header_text), (staged_source, source_text)):
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)

    if args.check:
        ok = True
        for path, staged in ((header_path, staged_header), (source_path, staged_source)):
            if not os.path.isfile(path) or read_file(path) != read_file(staged):
                sys.stderr.write("[build_shaders] out of date: %s\n" % path)
                ok = False
        sys.exit(0 if ok else 1)

    def files_equal(a, b):
        if not os.path.isfile(a) or not os.path.isfile(b):
            return False
        with open(a, "rb") as fa, open(b, "rb") as fb:
            return fa.read() == fb.read()

    def write_if_changed(path, text):
        # Atomically replace a complete staged file. Avoid touching mtimes (and
        # triggering a large engine rebuild) when generated content is equal.
        if os.path.isfile(path) and read_file(path) == text:
            return False
        fd, tmp = tempfile.mkstemp(prefix=".genesis_registry_", dir=out_dir)
        try:
            with os.fdopen(fd, "w", encoding="utf-8") as f:
                f.write(text)
            os.replace(tmp, path)
        finally:
            if os.path.exists(tmp):
                os.remove(tmp)
        return True

    # Publish per-shader artifacts only after every shader has generated
    # successfully. os.replace is atomic and the staging directory is on the
    # same filesystem as out_dir.
    for name in sorted(os.listdir(stage_dir)):
        if not name.endswith((".spv", ".metal")):
            continue
        staged = os.path.join(stage_dir, name)
        target = os.path.join(out_dir, name)
        if not files_equal(staged, target):
            os.replace(staged, target)

    h_changed = write_if_changed(header_path, header_text)
    cpp_changed = write_if_changed(source_path, source_text)

    # Only a fully successful generation may remove artifacts of deleted shaders.
    expected = set()
    for rel, _ in sources:
        ident = identifier_for(rel)
        expected.update({ident + ".spv", ident + ".metal"})
    for f in os.listdir(out_dir):
        if f.endswith((".spv", ".metal")) and f not in expected:
            os.remove(os.path.join(out_dir, f))

    print("[build_shaders] %d shaders -> GLSL:%d SPIR-V:%d MSL:%d WGSL:%d"
          % (len(sources), count_gl, count_vk, count_msl, count_wgsl))
    print("[build_shaders] %s %s" % ("wrote" if h_changed else "up-to-date", header_path))
    print("[build_shaders] %s %s" % ("wrote" if cpp_changed else "up-to-date", source_path))


if __name__ == "__main__":
    main()
