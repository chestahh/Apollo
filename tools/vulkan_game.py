"""Desktop Vulkan device and build-time SPIR-V. The default build needs neither tool."""

import ast
import os
from pathlib import Path
import re
from struct import pack, unpack
import sys
import zlib


SOURCE = Path("port/tools/vulkan")
DEVICE = Path("port/linux/vulkan")
FLAGS = f" -DHALO_VULKAN -I{SOURCE} -I{DEVICE}"
SUN = Path("port/linux/src/modern_sun_shader.inl")
SPOTS = Path("port/linux/src/modern_spots_gl.inl")
POST = Path("port/linux/src/xgpu_post.c")
SMAA = Path("port/third_party/smaa/SMAA.hlsl")

# The desktop updater installs at most 32 files. Ship one file and
# compile its sizes and checksums into the matching executable.
MODULES = {
    "draw.vert": "vertex",
    "draw.frag": "fragment",
    "draw.depth.frag": "fragment_depth",
    "draw.mask.frag": "coverage_fragment",
    "draw.mask.depth.frag": "coverage_depth",
    "draw.mask.surface.frag": "coverage_surface",
    "draw.surface.frag": "surface_fragment",
    "post.vert": "post_vertex",
    "post.frag": "post_fragment",
    "average.frag": "average_fragment",
    "resolve.frag": "resolve_fragment",
    "shadow.vert": "shadow_vertex",
    "shadow.frag": "shadow_fragment",
    "shadow.sky.frag": "sky_fragment",
    "projector.vert": "projector_vertex",
    "projector.frag": "projector_fragment",
}


def pack_shaders(folder):
    data = bytearray()
    entries = []
    for name, module in MODULES.items():
        code = (folder / (name + ".spv")).read_bytes()
        if len(code) < 20 or len(code) % 4 or code[:4] != pack("<I", 0x07230203):
            raise ValueError(f"Invalid SPIR-V module {name}")
        entries.append(f'{{ "{name}.spv", &{module}, {len(code)}, 0x{zlib.crc32(code):08x}u }},\n')
        data.extend(code)
    (folder / "vulkan-shaders.bin").write_bytes(data)
    (folder / "vulkan_shaders.inc").write_text("".join(entries), encoding="ascii")


def shader_string(path, name):
    body = re.search(r"static const char (?:\*const )?" + name + r"(?:\[\])? =\s*(.*?);$", path.read_text(), re.M | re.S)
    if not body:
        raise ValueError(f"Missing {name} in {path}")
    # C's array initializer is ordered. Braces in a Python literal make a set.
    literal = re.sub(r"/\*.*?\*/", "", body[1], flags=re.S).strip()
    if literal.startswith("{") and literal.endswith("}"):
        literal = literal[1:-1]
    return ast.literal_eval("(" + literal + ")")


def headers():
    sdk = os.environ.get("VULKAN_SDK")
    if not sdk:
        return ""
    path = Path(sdk) / ("Include" if os.name == "nt" else "include")
    return f' -I"{path.as_posix()}"'


def flags(source):
    if source.name in ("memory_watch.c", "win32_memory_watch.c", "win32_posix.c", "nv2a_psh.c", "port_config.c"):
        return " -DHALO_VULKAN"
    if source.name in ("d3d8_gl.c", "modern_shadows_gl.c", "sdl_platform.c", "hud_hires.c", "text_hires.c",
                       "menu_files.c", "mcc_texture_bridge.c", "xbox_textures.c", "xgpu_texture_names.c"):
        return FLAGS + (headers() if source.name == "d3d8_gl.c" else "")
    return ""


def objects(add_object, native, platform, out, **options):
    native += headers()
    add_object(DEVICE / "vulkan.c", native + FLAGS + f" -I{out.as_posix()}",
               generated=[out / "vulkan_shaders.inc"], **options)
    add_object(SOURCE / "nv2a_draw.c", native + FLAGS, **options)
    add_object(SOURCE / "nv2a_geometry.c", platform + FLAGS)


def shaders(n, platform, out):
    rule = platform + "_vulkan_shader"
    shell = "cmd /c " if os.name == "nt" else ""
    shared = out / "shadow_filter.glsl"
    n.rule(rule + "_filter", command="$python tools/vulkan_game.py $out")
    n.build(outputs=shared, rule=rule + "_filter", inputs=[SUN, SPOTS, Path("tools/vulkan_game.py")])
    post = out / "post.glsl"
    n.build(outputs=post, rule=rule + "_filter", inputs=[POST, SMAA, Path("tools/vulkan_game.py")])
    present = out / "present.glsl"
    n.build(outputs=present, rule=rule + "_filter", inputs=[POST, Path("tools/vulkan_game.py")])
    n.rule(rule, command=shell + f"glslc --target-env=vulkan1.3 -I{out.as_posix()} -DHALO_VULKAN $defines $in -o $out && "
                         "spirv-val --target-env vulkan1.3 $out")
    outputs = []
    variants = {
        "draw.depth.frag": ("draw.frag", "-DREPLACE_DEPTH"),
        "draw.surface.frag": ("draw.frag", "-DSURFACE_BLOOM"),
        "draw.mask.frag": ("draw.frag", "-DMULTISAMPLE"),
        "draw.mask.depth.frag": ("draw.frag", "-DMULTISAMPLE -DREPLACE_DEPTH"),
        "draw.mask.surface.frag": ("draw.frag", "-DMULTISAMPLE -DSURFACE_BLOOM"),
        "shadow.sky.frag": ("shadow.frag", "-DSKY_VISIBILITY"),
    }
    for name in MODULES:
        output = out / (name + ".spv")
        source, defines = variants.get(name, (name, ""))
        includes = []
        if name == "post.frag":
            includes.append(post)
        if name in ("post.frag", "average.frag"):
            includes.append(present)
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
        if source in ("shadow.vert", "draw.frag", "projector.frag"):
            includes.append(SOURCE / "projection.glsl")
        n.build(outputs=output, rule=rule, inputs=SOURCE / source, implicit=includes, variables={"defines": defines})
        outputs.append(output)
    package = out / "vulkan-shaders.bin"
    n.rule(rule + "_pack", command="$python tools/vulkan_game.py $out")
    n.build(outputs=package, implicit_outputs=[out / "vulkan_shaders.inc"], rule=rule + "_pack",
            inputs=outputs, implicit=[Path("tools/vulkan_game.py")])
    return [package]


def tone_shader():
    tone = shader_string(POST, "tone_map_source")

    def single(value):
        return unpack("f", pack("f", value))[0]

    # glslang folds 1 / 2.2 in double precision. Both GL drivers round
    # the denominator to single precision before taking the reciprocal.
    tone = tone.replace("1.0 / GAMMA", str(single(1 / single(2.2))))
    tone = tone.replace("color = add_bloom(color);", "if (bloom_gain > 0) color = add_bloom(color);")

    # NVIDIA GL contracts the GT curve before PQ encoding. For Neutral
    # it uses the scaled colour in both products of the blend without
    # rounding it first. Mesa keeps the original grouping.
    for expression, replacement in (
        ("(1.0 - linear_weight) * MID_POINT * pow(x / MID_POINT, TOE_STRENGTH) + linear_weight * x",
         "fma(fma(-linear_weight, MID_POINT, MID_POINT), pow(x / MID_POINT, TOE_STRENGTH), linear_weight * x)"),
        ("peak * (LINEAR_SECTION + k) - peak * k * exp(LINEAR_SECTION / k) * exp(-x / (k * peak))",
         "fma(peak, LINEAR_SECTION + k, -peak * k * (exp2(-x / peak * (1.44269504089 / k)) * exp(LINEAR_SECTION / k)))"),
        ("ucs.yz * chroma", "fma(-ucs.yz, vec2(smoothstep(0.0, 1.0, "
         f"fma(ucs.x, 1.0 / rgb_to_ictcp(vec3(target)).x, -0.98) * {single(1 / (single(1.16) - single(0.98)))})), ucs.yz)"),
        ("extended_reinhard(luminance, WHITE)",
         "(fma(luminance * luminance, 1.0 / (WHITE * WHITE), luminance) / (1.0 + luminance))"),
        ("value * (1.0 + value / (white * white))",
         "fma(value / (white * white), value, value)"),
        ("FADE * (largest - rolled) / peak + 1.0",
         "fma(FADE / peak, largest - rolled, 1.0)"),
        ("mix(color * (rolled / largest), vec3(rolled), neutral_fade(largest, rolled, peak))",
         "fma(color, vec3(rolled / largest), fma(-color, vec3(rolled / largest), vec3(rolled))"
         " * neutral_fade(largest, rolled, peak))"),
    ):
        if tone.count(expression) != 1:
            raise ValueError(f"Check tone mapping against {POST}: {expression}")
        tone = tone.replace(expression, f"(nvidia ? {replacement} : {expression})")
    return tone


def kernel(name, source):
    source = re.sub(r"^(uniform |out vec4 result;).*?\n", "", source, flags=re.M)
    return source.replace("void main()", f"void {name}()")


def present_shader():
    # Use the same conversion and noise for a filtered or multisampled source.
    source = shader_string(POST, "present_source")
    source = source.replace("textureLod(color_texture, vec2(position.x, 1.0 - position.y), 0.0).rgb",
                            "window_colour(position)")
    source = source.replace("float noise =", "precise float noise =")
    source = source.replace("0.06711056 * x + 0.00583715 * y", "fma(0.06711056, x, 0.00583715 * y)")
    source = source.replace("value * steps + 0.015625 + 0.96875 * noise",
                            "fma(value, steps, fma(0.96875, noise, 0.015625))")
    return kernel("present", source.replace("gl_FragCoord", "window_pixel"))


def post_shader():
    # Share the GL kernels. The Vulkan module supplies the samplers and
    # draw constants, and specialises one entry point per pass.
    result = shader_string(POST, "bloom_brightness")
    down, extract, blur, composite = shader_string(POST, "bloom_sources")
    # Round each highlighted channel before applying contrast. Reordering
    # the two scalar factors changes both 16-bit SDR and HDR results.
    extract = extract.replace("c * highlight * contrast", "fma(c, vec3(highlight), vec3(0.0)) * contrast")
    for name, source in (("downsample", down), ("extract", extract), ("blur", blur)):
        result += kernel(name, source)
    # Round the light from sand separately. In the 16-bit buffer,
    # rounding the unused headroom before applying the gain costs a level.
    combine = composite.replace("vec3 sand =", "precise vec3 sand =")
    combine = combine.replace("float room = 1.0 - smoothstep", "float occupied = smoothstep")
    combine = combine.replace("bloom_gain * room * glow",
                              "(nvidia ? fma(-bloom_gain, occupied, bloom_gain) : bloom_gain * (1.0 - occupied)) * glow")
    result += kernel("composite", combine)
    result += shader_string(POST, "usable_light")
    result += "#define HDR_BLOOM\n" + shader_string(POST, "hdr_bloom_source_light")
    result += kernel("hdr_scene", down) + kernel("hdr_extract", extract)
    # GL rounds the light from sand before adding it to the glow.
    hdr = shader_string(POST, "hdr_bloom_composite")
    hdr = hdr.replace("float room = 1.0 - smoothstep", "float occupied = smoothstep")
    addition = "return scene + bloom_gain * room * glow + 4.0 * bloom_gain * local.a * scene;"
    hdr = hdr.replace(addition, """if (nvidia) {
        precise vec3 sand = 4.0 * bloom_gain * local.a * scene;
        float gain = fma(-bloom_gain, occupied, bloom_gain);
        return fma(vec3(gain), glow, scene) + sand;
    }
    """ + addition.replace("room", "(1.0 - occupied)"))
    result += kernel("add_bloom", hdr)
    result += kernel("tone_map", tone_shader())
    result += kernel("fxaa", shader_string(POST, "fxaa_source"))
    # The window shaders measure rows from the bottom, including the
    # dither pattern. Vulkan's framebuffer coordinates start at the top.
    source = shader_string(POST, "fill_source")
    result += kernel("fill", source.replace("gl_FragCoord", "window_pixel").replace("color.rgb", "tone.rgb"))
    result += "#define SMAA_GLSL_4 1\n#define SMAA_RT_METRICS metrics\n#define SMAA_PRESET_HIGH 1\n"
    result += re.sub(r"[^\x00-\x7f]", " ", SMAA.read_text(encoding="latin1")) + "\n"
    for name, source in zip(("edges", "weights", "blend"), shader_string(POST, "smaa_mains"), strict=True):
        result += kernel(name, source)
    return result


if __name__ == "__main__" and Path(sys.argv[1]).name == "vulkan-shaders.bin":
    pack_shaders(Path(sys.argv[1]).parent)
elif __name__ == "__main__" and Path(sys.argv[1]).name == "post.glsl":
    Path(sys.argv[1]).write_text(post_shader())
elif __name__ == "__main__" and Path(sys.argv[1]).name == "present.glsl":
    Path(sys.argv[1]).write_text(present_shader())
elif __name__ == "__main__":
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
    shader += "#ifdef SCENE_RECEIVER\n#define SUN\n" + shader_string(SUN, "sun_bias") + "#endif\n"
    lighting = shader_string(SUN, "sun_lighting")
    lighting = lighting[lighting.index("vec2 sun_tile_uv("):].replace("sampler2D ", "texture2D ")
    shader += re.sub(r"textureGather\((\w+),", r"textureGather(sampler2D(\1,shadow_sampler),", lighting)
    Path(sys.argv[1]).write_text(shader)
