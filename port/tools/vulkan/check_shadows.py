"""Compare present_test --shadows with the desktop Classic filter."""

import ast
from pathlib import Path
import re
import sys

import moderngl

from check_game import rgb


def shader(name):
    source = Path("port/linux/src/xgpu_post.c").read_text()
    body = re.search(r"static const char " + name + r"\[\] =\s*(.*?);$", source, re.M | re.S)
    if not body:
        raise ValueError(f"Missing GL shader {name}")
    return "#version 450 core\n" + ast.literal_eval("(" + body[1] + ")")


def check(ctx, directory, scale):
    width = 128 * scale
    size = width if scale == 2 else width // 2
    target = ctx.simple_framebuffer((width, width))
    target.clear()
    target.clear(1, 1, 1, 1, viewport=(0, 0, width // 2 + 1, width - 5))
    target.clear(1, 0, 0, 1, viewport=(width - 7, 1, 7, width - 1))
    image = ctx.texture((width, width), 4, target.read(components=4))
    program = ctx.program(vertex_shader=shader("vertex_source"), fragment_shader=shader("shadow_blur_source"))
    triangle = ctx.vertex_array(program, [])
    sampler = ctx.sampler(border_color=(0, 0, 0, 0))
    sampler.use(0)
    program["metrics"].value = (1 / size, 1 / size, size, size)
    passes = [(1 / size, 0, size / 128, 0), (0, 1 / size, size / 128, 0)]
    if size != width:
        passes.insert(0, (0, 0, 0.5, 0))
    for blur in passes:
        program["blur"].value = blur
        image.use(0)
        image = ctx.texture((size, size), 4)
        target = ctx.framebuffer([image])
        target.use()
        triangle.render(vertices=3)
    pixels = target.read(components=3)
    candidate = rgb(directory / f"shadow-{scale}.bmp", (size, size))
    errors = [sum(a != b for a, b in zip(pixels[2-i::3], plane)) for i, plane in enumerate(candidate)]
    print(f"Classic {width} to {size}, differing channel values {sum(errors)}")
    return not any(errors)


if __name__ == "__main__":
    options = {"backend": "egl"} if sys.platform == "linux" else {}
    with moderngl.create_standalone_context(require=450, **options) as context:
        results = [check(context, Path(sys.argv[1]), scale) for scale in (2, 4, 8)]
        sys.exit(0 if all(results) else 1)
