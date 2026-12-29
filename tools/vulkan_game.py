"""Desktop Vulkan device and build-time SPIR-V. The default build needs neither tool."""

import ast
import os
from pathlib import Path
import re
import sys


SOURCE = Path("port/tools/vulkan")
DEVICE = Path("port/linux/vulkan")
FLAGS = f" -DHALO_VULKAN -I{SOURCE} -I{DEVICE}"
SUN = Path("port/linux/src/modern_sun_shader.inl")
SPOTS = Path("port/linux/src/modern_spots_gl.inl")


def shader_string(path, name):
    body = re.search(r"static const char " + name + r"\[\] =\s*(.*?);$", path.read_text(), re.M | re.S)
    if not body:
        raise ValueError(f"Missing {name} in {path}")
    return ast.literal_eval("(" + re.sub(r"/\*.*?\*/", "", body[1], flags=re.S) + ")")


def headers():
    sdk = os.environ.get("VULKAN_SDK")
    if not sdk:
        return ""
    path = Path(sdk) / ("Include" if os.name == "nt" else "include")
    return f' -I"{path.as_posix()}"'


def flags(source):
    if source.name in ("memory_watch.c", "win32_memory_watch.c", "nv2a_psh.c"):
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
    shared = out / "shadow_filter.glsl"
    n.rule(rule + "_filter", command="$python tools/vulkan_game.py $out")
    n.build(outputs=shared, rule=rule + "_filter", inputs=[SUN, SPOTS, Path("tools/vulkan_game.py")])
    n.rule(rule, command=shell + f"glslc --target-env=vulkan1.3 -I{out.as_posix()} -DHALO_VULKAN $defines $in -o $out && "
                         "spirv-val --target-env vulkan1.3 $out")
    outputs = []
    for name in ("draw.vert", "draw.frag", "draw.depth.frag", "shadow.vert", "shadow.frag", "shadow.sky.frag",
                 "projector.vert", "projector.frag"):
        output = out / (name + ".spv")
        source, defines = {"draw.depth.frag": ("draw.frag", "-DREPLACE_DEPTH"),
                           "shadow.sky.frag": ("shadow.frag", "-DSKY_VISIBILITY")}.get(name, (name, ""))
        includes = []
        if name.startswith("projector."):
            includes.append(SOURCE / "projector.glsl")
        if name.startswith(("draw.", "projector.")):
            includes.append(SOURCE / "spot_state.glsl")
        if name.startswith("shadow."):
            includes.append(SOURCE / "shadow.glsl")
        if name.startswith("draw."):
            includes.append(SOURCE / "draw.glsl")
            if name.endswith(".frag"):
                includes.append(SOURCE / "local_shadow.glsl")
        if source in ("draw.frag", "projector.frag"):
            includes.extend([SOURCE / "dot.glsl", shared])
        if name in ("shadow.vert", "draw.frag", "draw.depth.frag", "projector.frag"):
            includes.append(SOURCE / "projection.glsl")
        n.build(outputs=output, rule=rule, inputs=SOURCE / source, implicit=includes, variables={"defines": defines})
        outputs.append(output)
    return outputs


if __name__ == "__main__":
    # The game fetches projected depths by texel, without a sampler.
    shader = shader_string(SUN, "shadow_filter").replace("sampler2D ", "texture2D ")
    spots = shader_string(SPOTS, "spot_shader") % ""
    shader += "layout(binding=7) uniform texture2DArray spot_maps;\n"
    shader += spots[spots.index("float spot_depth("):]
    # The receiver block supplies the GL uniforms. Both the cube and
    # the sun use the same nearest sampler for their four-texel gathers.
    shader += "layout(binding=8) uniform sampler shadow_sampler;\n"
    for i, name in enumerate(("sun_bsp", "sun_objects", "sun_far_bsp", "sun_far_objects"), 2):
        shader += f"#define {name} maps[{i}]\n"
    coverage = shader_string(SUN, "sun_coverage")
    shader += coverage[coverage.index("float sun_detail_fade("):]
    shader += "#ifndef SCENE_RECEIVER\n"
    shader += shader_string(SUN, "model_sun_search").replace("sampler2D ", "texture2D ")
    shader += "#define SUN_FILTER local_filter\n#else\n#define SUN_FILTER sun_soft\n#endif\n"
    lighting = shader_string(SUN, "sun_lighting")
    lighting = lighting[lighting.index("vec2 sun_tile_uv("):].replace("sampler2D ", "texture2D ")
    shader += re.sub(r"textureGather\((\w+),", r"textureGather(sampler2D(\1,shadow_sampler),", lighting)
    Path(sys.argv[1]).write_text(shader)
