"""Desktop Vulkan device and build-time SPIR-V. The default build needs neither tool."""

import os
from pathlib import Path


SOURCE = Path("port/tools/vulkan")
DEVICE = Path("port/linux/vulkan")
FLAGS = f" -DHALO_VULKAN -I{SOURCE} -I{DEVICE}"


def headers():
    sdk = os.environ.get("VULKAN_SDK")
    if not sdk:
        return ""
    path = Path(sdk) / ("Include" if os.name == "nt" else "include")
    return f' -I"{path.as_posix()}"'


def flags(source):
    if source.name in ("memory_watch.c", "win32_memory_watch.c"):
        return " -DHALO_VULKAN"
    if source.name in ("d3d8_gl.c", "modern_shadows_gl.c", "sdl_platform.c", "hud_hires.c", "text_hires.c",
                       "menu_files.c", "mcc_texture_bridge.c", "xbox_textures.c", "xgpu_texture_names.c"):
        return FLAGS + (headers() if source.name == "d3d8_gl.c" else "")
    return ""


def objects(add_object, native, platform, **options):
    native += headers()
    add_object(DEVICE / "vulkan.c", native + FLAGS, **options)
    add_object(SOURCE / "nv2a_draw.c", native + FLAGS, **options)
    add_object(SOURCE / "nv2a_geometry.c", platform + FLAGS)


def shaders(n, platform, out):
    rule = platform + "_vulkan_shader"
    shell = "cmd /c " if os.name == "nt" else ""
    n.rule(rule, command=shell + "glslc --target-env=vulkan1.3 -DHALO_VULKAN $defines $in -o $out && "
                         "spirv-val --target-env vulkan1.3 $out")
    outputs = []
    for name in ("draw.vert", "draw.frag", "draw.depth.frag", "shadow.vert", "shadow.frag",
                 "projector.vert", "projector.frag"):
        output = out / (name + ".spv")
        depth = name == "draw.depth.frag"
        includes = []
        if name.startswith("shadow."):
            includes.append(SOURCE / "shadow.glsl")
        if name.startswith("draw."):
            includes.append(SOURCE / "draw.glsl")
            if name.endswith(".frag"):
                includes.append(SOURCE / "local_shadow.glsl")
        if name.endswith(".frag") and name != "shadow.frag":
            includes.append(SOURCE / "dot.glsl")
        if name in ("shadow.vert", "draw.frag", "draw.depth.frag", "projector.frag"):
            includes.append(SOURCE / "projection.glsl")
        n.build(outputs=output, rule=rule, inputs=SOURCE / ("draw.frag" if depth else name),
                implicit=includes,
                variables={"defines": "-DREPLACE_DEPTH" if depth else ""})
        outputs.append(output)
    return outputs
