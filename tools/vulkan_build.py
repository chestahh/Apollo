"""Build the standalone 32-bit Vulkan fixture from the repository root."""

import argparse
import ast
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

from ninja_syntax import Writer, escape


SOURCE = Path("port/tools/vulkan")
BUILD = Path("build/vulkan")
WINDOWS = sys.platform == "win32"
EXE = ".exe" if WINDOWS else ""
PROBE = BUILD / ("vulkan_probe" + EXE)
FAILURE_TEST = BUILD / ("vulkan_failure_test" + EXE)


def sdk_tool(sdk, name):
    binary = name + EXE
    if sdk:
        path = sdk / ("Bin" if WINDOWS else "bin") / binary
        if path.is_file():
            return path
    found = shutil.which(binary)
    if not found:
        sys.exit(f"Cannot find {binary}. Set VULKAN_SDK or add it to PATH.")
    return Path(found)


def draw_headers():
    # Use the port's CPU texel conversion verbatim, without the GL cache or SDL headers.
    port = Path("port/linux/src")
    declarations = Path("port/include/xdk")
    types = (declarations / "xdk_d3d8.h").read_text()
    enums = (declarations / "xdk_pdb.h").read_text()
    formats = "\n".join(re.findall(r"^#define D3DVSDT_\w+ .*", types, re.M))
    formats += "\n" + re.search(r"^#define D3DLOCK_READONLY .*", types, re.M)[0]
    formats += "\nenum {\n" + "\n".join(re.findall(r"^ +D3DPT_\w+ = \d+,", enums, re.M)) + "\n};\n"
    text = (port / "xbox_textures.c").read_text()
    header = (port / "xgpu.h").read_text()
    description = header[header.index("struct xgpu_texture_description\n{"):]
    decoder = description[:description.index("};") + 2] + "\n"
    decoder += text[text.index("enum texel_kind"):text.index("static unsigned long floor_log2")]
    decoder += text[text.index("static unsigned long level_dimension"):text.index("void xgpu_texture_describe")]
    decoder += text[text.index("struct swizzle_masks\n{"):text.index("#ifdef HALO_GLES", text.index("static BOOL decode_level"))]
    decoder += text[text.index("static unsigned long color565"):text.index("#ifdef HALO_ANDROID", text.index("static void dxt_decode_level"))]
    codes = re.findall(r"\[(0x\w+)\] = \{ _texel_", decoder)
    decoder += "static const unsigned char known_format[] = {\n"
    decoder += "".join(f"\t[{code}] = 1,\n" for code in codes) + "};\n"
    for name, contents in (("draw_formats.h", formats), ("draw_texels.inl", decoder)):
        path = BUILD / name
        if not path.exists() or path.read_text() != contents:
            path.write_text(contents)


def fixture_inputs():
    xbox = Path("source/rasterizer/xbox")
    table = (xbox / "rasterizer_xbox_vertex_shaders.c").read_text()
    entries = re.findall(r"^\s*VERTEX_SHADER_ENTRY\((0x[\da-fA-F]+),\s*(0x[\da-fA-F]+)\)", table, re.M)
    if len(entries) <= 58:
        sys.exit("Cannot find vertex program 58 in the Xbox shader table")
    offset, size = (int(field, 16) for field in entries[58])
    data = (xbox / "rasterizer_xbox_vertex_shaders_data.inc").read_text()
    data = re.sub(r"/\*.*?\*/|//[^\n]*", "", data, flags=re.S)
    words = [int(word, 16) for word in re.findall(r"0x[0-9A-Fa-f]{8}\b", data)]
    if offset % 4 or size != 116 or offset + size > 4 * len(words):
        sys.exit("Unexpected vertex program 58")
    vertex = words[offset // 4:(offset + size) // 4]
    programs = bytearray()
    for start, length in entries:
        start, length = int(start, 16), int(length, 16)
        if start % 4 or length % 16 != 4 or start + length > 4 * len(words):
            sys.exit("Invalid vertex table entry")
        programs.extend(struct.pack(f"<{length // 4}I", *words[start // 4:(start + length) // 4]))
    (BUILD / "programs.bin").write_bytes(programs)
    # PROJECT2D, final ABCD and EFG. Keep the program in the build directory.
    for name, rgb in (("modulate", 0x08010000), ("texture", 8)):
        (BUILD / (name + ".bin")).write_bytes(struct.pack("<32I", *vertex, 1, rgb, 0x1800))

    # Exchange the first two DPH row selectors while preserving the output masks.
    vertex[2], vertex[6] = vertex[6], vertex[2]
    (BUILD / "swapped.bin").write_bytes(struct.pack("<32I", *vertex, 1, 0x08010000, 0x1800))

    source = Path("port/linux/src/modern_sun_shader.inl").read_text()
    body = re.search(r"static const char shadow_filter\[\] =\s*(.*?);$", source, re.M | re.S)
    if not body:
        sys.exit("Cannot find the OpenGL shadow filter in modern_sun_shader.inl")
    shader = ast.literal_eval("(" + re.sub(r"/\*.*?\*/", "", body[1], flags=re.S) + ")")
    include = BUILD / "shadow_filter.glsl"
    if not include.exists() or include.read_text() != shader:
        include.write_text(shader)


def gl_reference(ninja, target, decoder):
    # Compile the same translator sources as d3d8_gl, without linking the game.
    includes = (" -fms-extensions -DHALO_LINUX_PLATFORM_LAYER -Iport/linux/src"
                " -iquote port/linux/include -Isource -Isource/cseries -Iport/include/xdk"
                " -Wno-pragma-pack -Wno-ignored-attributes -Wno-microsoft-anon-tag"
                " -Wno-duplicate-decl-specifier")
    if WINDOWS:
        includes += (" -D_CRT_SECURE_NO_WARNINGS -include port/windows/include/halo_windows_prefix.h"
                     " -Iport/windows/include/posix -Iport/windows/include/crt -Iport/windows/include")
    else:
        semantics = BUILD / "platform_semantics.h"
        subprocess.run([sys.executable, "tools/linux_msvc_semantics.py", "--inlines", "port/include/xdk",
                        "--output", semantics], check=True)
        includes += (" -fshort-wchar -malign-double -include port/linux/include/halo_linux_prefix.h"
                     f" -Iport/linux/include -include {semantics} -ffunction-sections")
    if os.environ.get("SDL3_INCLUDE"):
        includes += ' -I"' + escape(os.environ["SDL3_INCLUDE"]) + '"'
    ninja.rule("gl_cc", f"clang {target} -std=gnu11 -ffp-contract=off {includes} -MMD -MF $out.d -c $in -o $out",
               depfile="$out.d", deps="gcc")
    objects = [decoder, BUILD / "nv2a_draw.o"]
    for name in ("gl_reference", "nv2a_vsh", "nv2a_psh", "xgpu_text", "plasma_model_shader",
                 "mcc_environment_shader_gl"):
        obj = BUILD / (name + ".o")
        folder = SOURCE if name == "gl_reference" else Path("port/linux/src")
        ninja.build(obj, "gl_cc", folder / (name + ".c"))
        objects.append(obj)
    ninja.rule("gl_link", "clang " + target + " $in " + ("-fuse-ld=lld" if WINDOWS else "-Wl,--gc-sections") + " -o $out")
    ninja.build(BUILD / ("gl_reference" + EXE), "gl_link", objects)


def build(sdk, check, gl):
    # Linux Vulkan structures have the host's i386 alignment, like the posix_ files.
    target = "--target=i686-pc-windows-msvc" if WINDOWS else "-m32"
    link = "-fuse-ld=lld" if WINDOWS else "-ldl"
    flags = "-std=gnu89 -ffp-contract=off -Wall -Wextra -Werror -Wdeclaration-after-statement"
    if WINDOWS:
        flags += " -D_CRT_SECURE_NO_WARNINGS"
    if sdk:
        include = sdk / ("Include" if WINDOWS else "include")
        if not (include / "vulkan/vulkan_core.h").is_file():
            sys.exit(f"Missing Vulkan headers under {include}")
        flags += f' -I"{escape(str(include))}"'
    glslc = sdk_tool(sdk, "glslc")
    validator = sdk_tool(sdk, "spirv-val")
    graph = BUILD / "build.ninja"
    BUILD.mkdir(parents=True, exist_ok=True)
    fixture_inputs()
    draw_headers()
    with graph.open("w", encoding="utf-8") as out:
        ninja = Writer(out)
        ninja.variable("builddir", BUILD)
        ninja.rule("cc", f"clang {target} {flags} -Ibuild/vulkan -MMD -MF $out.d -c $in -o $out",
                   depfile="$out.d", deps="gcc")
        ninja.rule("link", f"clang {target} $in {link} -o $out")
        ninja.rule("glsl", f'"{escape(str(glslc))}" --target-env=vulkan1.3 -Ibuild/vulkan $in -o $out')

        def compile_source(name):
            obj = BUILD / (name + ".o")
            ninja.build(obj, "cc", SOURCE / (name + ".c"))
            return obj

        translator = [compile_source("nv2a_decode"), compile_source("nv2a_spirv")]
        if gl:
            gl_reference(ninja, target, translator[0])
        objects = translator + [compile_source(name) for name in (
            "vulkan_device", "vulkan_frames", "vulkan_resources", "vulkan_render", "vulkan_triangle",
            "vulkan_texture", "vulkan_draw", "nv2a_draw", "nv2a_geometry", "nv2a_texture",
        )]
        ninja.build(PROBE, "link", [compile_source("vulkan_probe"), *objects])
        if check:
            ninja.build(BUILD / ("nv2a_test" + EXE), "link", [compile_source("nv2a_test"), *translator])
            ninja.build(FAILURE_TEST, "link", [compile_source("vulkan_failure_test"), *objects])
        shaders = []
        for name in ("triangle.vert", "triangle.frag", "layers.vert", "reference.vert", "reference.frag", "soft.frag",
                     "draw.vert", "draw.frag"):
            shader = BUILD / (name + ".spv")
            dependencies = [glslc]
            if name == "soft.frag":
                dependencies.append(BUILD / "shadow_filter.glsl")
            if name.startswith("draw."):
                dependencies.append(SOURCE / "draw.glsl")
            if name == "draw.frag":
                dependencies.append(SOURCE / "dot.glsl")
            ninja.build(shader, "glsl", SOURCE / name, implicit=dependencies)
            shaders.append(shader)
    subprocess.run(["ninja", "-f", graph], check=True)
    if check:
        for name in ("modulate", "texture", "swapped"):
            modules = [BUILD / f"{name}.{stage}.spv" for stage in ("vert", "frag")]
            subprocess.run([BUILD / ("nv2a_test" + EXE), BUILD / (name + ".bin"), *modules], check=True)
            shaders.extend(modules)
    for shader in shaders:
        subprocess.run([validator, "--target-env", "vulkan1.3", shader], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="run the Vulkan validation checks")
    parser.add_argument("--gl", action="store_true", help="also compare with desktop OpenGL (ModernGL and SDL3 headers)")
    args = parser.parse_args()
    if args.gl and not args.check:
        parser.error("--gl requires --check")
    sdk = None
    if os.environ.get("VULKAN_SDK"):
        sdk = Path(os.environ["VULKAN_SDK"])
    elif (BUILD / "sdk" / ("Include" if WINDOWS else "include")).is_dir():
        sdk = BUILD / "sdk"
    build(sdk, args.check, args.gl)
    if args.check:
        env = os.environ.copy()
        env.setdefault("VK_LAYER_ENABLES", "VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT")
        if WINDOWS and sdk and (sdk / "Bin32/VkLayer_khronos_validation.json").is_file():
            env.setdefault("VK_LAYER_PATH", str((sdk / "Bin32").resolve()))
        subprocess.run([sys.executable, SOURCE / "check.py", PROBE, FAILURE_TEST, *(["--gl"] if args.gl else [])],
                       env=env, check=True)


if __name__ == "__main__":
    main()
