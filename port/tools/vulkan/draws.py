"""Compare bounded NV2A draws with the desktop GL translators."""

import ctypes
from pathlib import Path
import re
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory


WIDTH, HEIGHT = 256, 128
FRAME = WIDTH * HEIGHT * 4
IDENTITY = [float(i % 5 == 0) for i in range(16)]
STAGES = {
    0: [0], 1: [1], 2: [2], 3: [3], 4: [4], 5: [5],
    6: [1, 6], 7: [1, 7], 9: [4, 17, 9], 10: [4, 17, 10],
    11: [4, 17, 11], 12: [4, 17, 17, 12], 13: [4, 17, 17, 13],
    14: [4, 17, 17, 14], 15: [1, 15], 16: [1, 16], 17: [4, 17],
    18: [4, 17, 17, 18],
}


def texture(code, red=73):
    # Independent, known RGBA values. Use different rows and columns in both
    # memory layouts and put poison in the padding of the linear rows.
    source = bytearray([0xcd] * 512)
    rgba = bytearray()
    if code in (12, 14, 15):
        source.clear()
        for word in (0xf800, 0x07e0, 0x001f, 0xffff):
            if code == 14:
                source.extend(b"\xaa" * 8)
            if code == 15:
                source.extend(b"\xcc" + bytes(7))
            source.extend(struct.pack("<HHI", word, 0, 0))
        for i in range(64):
            rgb = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 255)][i // 32 * 2 + i % 8 // 4]
            rgba.extend((*rgb, {12: 255, 14: 170, 15: 204}[code]))
        return source.ljust(512, b"\0"), rgba
    linear = {16: 2, 17: 5, 18: 6, 19: 0, 22: 41, 23: 40, 27: 1, 28: 3,
              29: 4, 30: 7, 31: 25, 32: 26, 36: 36, 37: 37, 46: 42, 47: 43,
              48: 44, 49: 45, 53: 50, 54: 51, 55: 39, 61: 56, 62: 57,
              63: 58, 64: 59, 65: 60}
    kind = linear.get(code, code)
    for y in range(8):
        for x in range(8):
            r, g, b, a = red + x * 13, 26 + y * 29, 43 + x + y, 211 - x * 11
            t = r if x % 2 else g
            texels = {
                0: ([t], [t,t,t, 255]), 1: ([t], [t]*4), 11: ([t], [t, 255-t, 73, 255]),
                6: ([b,g,r,a], [r,g,b,a]), 7: ([b,g,r,a], [r,g,b, 255]),
                25: ([a], [255, 255, 255,a]), 26: ([t,a], [t,t,t,a]),
                40: ([r,g], [r,g, 0, 255]), 41: ([b,r], [r, 0,b, 255]),
                51: ([0,r, 0,g], [r,g, 0, 255]), 58: ([r,g,b,a], [r,g,b,a]),
                59: ([a,r,g,b], [r,g,b,a]), 60: ([a,b,g,r], [r,g,b,a]),
            }
            if kind in texels:
                data, value = texels[kind]
            elif kind in (36, 37):
                data = [t, 128] if kind == 36 else [128,t]
                value = [round((t - 16) * 298 / 256)] * 3 + [255]
            elif kind in (42, 43, 44, 45, 50):
                data = ([0, 0] if kind < 44 else []) + [0,t]
                value = [t,t,t, 255]
            else:
                # Saturated channels distinguish component order and bit widths.
                bits = {2: 0xfc00, 3: 0x7c00, 4: 0xff00, 5: 0xf800,
                        39: 0xfc00, 56: 0xf801, 57: 0xf00f}[kind]
                data = struct.pack("<H", bits if x < y else 0xffff)
                value = [255, 0, 0, 255] if x < y else [255]*4
            morton = sum((((x >> k) & 1) + 2 * ((y >> k) & 1)) << (2*k) for k in range(3))
            offset = 64*y + x*len(data) if code in linear else morton*len(data)
            source[offset:offset+len(data)] = bytes(data)
            rgba.extend(value)
    return source, rgba


def element(kind):
    count = 3 if kind == 0x72 else kind >> 4
    if kind == 0x40:
        return bytes([192, 128, 64, 224]), [64/255, 128/255, 192/255, 224/255]
    if kind == 0x16:
        return struct.pack("<I", 512 | 256 << 11 | 384 << 22), [512/1023, 256/1023, 384/511, 1]
    fmt, values, scale = {
        1: ("h", [16384, -32768, 8192, 24576], 32767), 2: ("f", [0.25, 0.5, 0.75, 0.625], 1),
        4: ("B", [64, 128, 192, 224], 255), 5: ("h", [1, 0, -1, 1], 1),
    }[kind & 15]
    values = values[:count]
    return struct.pack("<" + fmt * count, *values), [max(-1,x/scale) for x in values] + [0, 0, 0, 1][count:]


class Draw:
    def __init__(self, name, primitive=8, source=0, kind=0x42, code=6, modes=(), program=b"", red=73):
        self.name, self.primitive, self.source = name, primitive, source
        self.kind, self.code, self.program = kind, code, program
        self.address, self.owner = 0x8000, 1
        self.base = 1 if source == 1 else 0
        self.indices = [1, 2, 3, 4] if source == 1 else [0xffff, 1, 1, 1]
        if primitive == 5:
            self.indices.pop()
        self.modes = modes
        output = 7 + len(modes) if modes and modes[-1] not in (0, 5, 10, 17) else 4
        self.abcd, self.efg = output, (16 + output) << 8
        self.flags = [0, 0, 0, 0, 0]
        self.stages = []
        self.options = 0
        self.reversed = 0
        self.diagnostic = bool(program)
        self.constants = [[(1 + (i * 7 + j * 3) % 11) / 16 for j in range(4)] for i in range(192)]
        self.constants[58:60] = [[128, -64, 1, 0], [127.5, 63.5, 0, 0]]
        self.c0 = [[0.25, 0.375, 0.75,(i+1)/8] for i in range(8)]
        self.c1 = [[(i+1)/8, 0.5, 0.25, 0.75] for i in range(8)]
        self.final = [[0.625, 0.75, 0.5, 1], [1, 0.25, 0.875, 0.5]]
        self.bump = [[0.08, 0.01, 0.02, 0.07]] * 4
        self.luminance = [[0.75, 0.125, 0, 0]] * 4
        self.transforms = IDENTITY * 3
        self.raw, self.rgba = texture(code, red)
        self.vertices = []
        self.packed, colour = element(kind)
        corners = [(-1, 1),(-1, -1),(1, -1),(1, 1)]
        if primitive in (6, 9):
            corners[2:] = reversed(corners[2:])
        for x, y in corners:
            v = [[0.375, 0.25, 0.875, 1] for _ in range(16)]
            v[0] = [x, y, 0.5, 1]
            if primitive < 5:
                v[0] = [x * 0.5 + 1/256, y * 0.5 + 1/128, 0.5, 1]
            v[3] = colour
            v[9] = [(x+1)/2, (1-y)/2, 0.75, 1]
            v[10:13] = [[0.34, 0.15, 0.21, 0.91], [0.12, 0.31, 0.51, 0.35], [0.67, 0.21, 0.43, 0.68]]
            self.vertices.append(v)

    def record(self):
        header = [self.primitive, self.source, self.base, len(self.indices), self.kind,
                  self.code, self.address, self.owner, len(self.program)//16, self.diagnostic, self.reversed,
                  sum(m << (5*i) for i, m in enumerate(self.modes)), len(self.stages) | self.options,
                  self.abcd, self.efg, *self.flags]
        record = bytearray(struct.pack("<20I", *header))
        record.extend(b"".join(struct.pack("<4I", *s) for s in self.stages).ljust(128, b"\0"))
        for group in (self.constants, self.c0, self.c1, self.final, self.bump, self.luminance):
            for row in group:
                record.extend(struct.pack("<4f", *row))
        record.extend(self.program.ljust(136*16, b"\0"))
        record.extend(struct.pack("<48f", *self.transforms))
        record.extend(struct.pack("<8H", *(self.indices + [0]*(8-len(self.indices)))))
        data = bytearray(2048)
        for i, vertex in enumerate(self.vertices):
            offset = 256 * (i + self.base + (1 if self.source == 1 else 0))
            for j, value in enumerate(vertex):
                struct.pack_into("<4f", data, offset + 16*j, *value)
            if self.source != 2:
                data[offset+48:offset+48+len(self.packed)] = self.packed
        palette = b"".join(bytes((73, 255-t,t, 255)) for t in range(256))
        return record + data + self.raw + palette


def cases(directory):
    for i in range(12):
        draw = Draw(f"reuse {i}", modes=[1], red=93 if i == 7 else 73)
        draw.abcd = 0x08010000
        if i == 6:
            draw.final[0][0] = 0.25
        if i == 8:
            draw.vertices[0][0][0] = 0
        if i == 9:
            draw.owner += 1
        if i == 10:
            draw.address += 256
        yield draw
    for primitive in range(1, 11):
        for source in range(3):
            draw = Draw(f"primitive {primitive} source {source}", primitive, source)
            if source == 2:
                draw.transforms[12] = 0.125
                for vertex in draw.vertices[1:]:
                    vertex[3] = [0, 0, 0, 0]
            yield draw
    formats = (directory / "draw_formats.h").read_text()
    for kind in re.findall(r"#define D3DVSDT_(?!NONE)\w+ (0x\w+)", formats):
        yield Draw("vertex " + kind, kind=int(kind, 16))
    decoder = (directory / "draw_texels.inl").read_text()
    for code in re.findall(r"\[(0x\w+)\] = \{ _texel_", decoder):
        yield Draw("texture " + code, code=int(code, 16), modes=[1])
    for mode, modes in STAGES.items():
        draw = Draw(f"stage {mode}", modes=modes)
        if mode == 5:
            for vertex in draw.vertices:
                vertex[9][0] -= 0.5
        yield draw
    for reversed_depth in (0, 1):
        for positive in (0, 1):
            draw = Draw(f"depth {reversed_depth} {positive}", modes=STAGES[10])
            draw.reversed = reversed_depth
            if not positive:
                for vertex in draw.vertices:
                    vertex[11] = [0, 0, 0, 1]
            yield draw
    draw = Draw("signed channels", modes=[1])
    draw.flags[3] = 15
    yield draw
    draw = Draw("kill", modes=[4])
    draw.flags[4] = 1
    for v in draw.vertices:
        v[9][3] = 0
    yield draw
    draw = Draw("dependent", modes=[4, 1, 15])
    draw.flags[0] = 1 << 16
    yield draw
    for mapping in range(1, 8):
        draw = Draw(f"mapped {mapping}", modes=STAGES[9])
        draw.flags[1] = mapping * 17
        yield draw
    draw = Draw("permuted indices", 5, 1, modes=[1])
    draw.indices = [4, 2, 3]
    yield draw
    for i in range(8):
        draw = Draw(f"combiner {i}", modes=[1])
        draw.options = 0x11000 | (256 if i & 1 else 0)
        draw.stages = [((8 | i << 5) << 24 | 0x010502, 0xc00 | (i*8+i) << 12,
                        0x18110000, 0xc0), (0x0c020000, 0xd0, 0x1c110000, 0xd0)]
        draw.abcd, draw.efg = 0x0d0f0100, 0x04051de0
        yield draw
    draw = Draw("eight stages", modes=[1])
    draw.stages = [(0x08010000, 0x0c0, 0x18110000, 0xc0)] + [(0x0c020100, 0xc00, 0x1c200000, 0xc0)] * 7
    draw.abcd = draw.efg = 0
    draw.options = 0x11000
    yield draw
    draw = Draw("late write", source=2)
    draw.indices[2] |= 8
    draw.vertices[2][3] = [0.5, 0.25, 0.125, 1]
    yield draw
    data = (directory / "programs.bin").read_bytes()
    i = 0
    while data:
        size = (struct.unpack_from("<I", data)[0] >> 16) * 16
        yield Draw(f"program {i}", program=data[4:4+size])
        if i == 58:
            for index, reverse in enumerate((0, 1, 0, 0)):
                draw = Draw(f"projected {index}", modes=[1], program=data[4:4+size])
                draw.diagnostic = False
                draw.reversed = reverse
                draw.constants[:4] = [[0.75, 0, 0, 0.125], [0, 0.5, 0, -0.25], [0, 0, 0, 0.5], [0, 0, 0, 1]]
                if index == 3:
                    draw.constants[0][3] = -0.125
                for vertex in draw.vertices:
                    vertex[8] = vertex[9]
                yield draw
        i += 1
        data = data[4+size:]


def reference(ctx, target, draw, shaders, serial):
    import moderngl as gl

    vertex, fragment = shaders.split("\n// fragment\n")
    if draw.diagnostic:
        vertex = vertex.replace("void main(", "out vec4 probe_position;\nvoid main(")
        vertex = vertex.rsplit("}", 1)[0] + "probe_position = gl_Position; gl_Position = v0_in; }"
        fragment = """#version 450
            in vec4 xD0, xD1, xT0, xT1, xT2, xT3, probe_position;
            in float xFog;
            out vec4 result;
            void main() {
                vec4 v[8] = vec4[](xD0,xD1,xT0,xT1,xT2,xT3,probe_position,vec4(xFog));
                result = v[int(gl_FragCoord.x)/32] * 0.25 + 0.5;
            }"""
    shader = ctx.program(vertex_shader=vertex, fragment_shader=fragment)
    for name, rows in (("c", draw.constants), ("texture_scale", [[1]*4]*4), ("ps_c0", draw.c0),
                       ("ps_c1", draw.c1), ("bump_matrix", draw.bump), ("bump_luminance", draw.luminance)):
        if name in shader:
            shader[name].write(b"".join(struct.pack("<4f", *r) for r in rows[:shader[name].array_length]))
    for name, row in (("viewport_scale", (128, -64, 1, 0)), ("viewport_offset", (128, 64, 0, 0)),
                      ("ps_final_c0", draw.final[0]), ("ps_final_c1", draw.final[1])):
        if name in shader:
            shader[name].value = row

    def layer(index):
        return bytes(b ^ (index*23 if j % 4 == 0 else 0) for j, b in enumerate(draw.rgba))

    textures = []
    for i, mode in enumerate(draw.modes):
        if f"tex{i}" not in shader:
            continue
        if mode in (2, 13):
            texture = ctx.texture3d((8, 8, 2), 4, layer(1) + layer(2))
            texture.repeat_z = False
        elif mode in (3, 11, 12, 14, 18):
            texture = ctx.texture_cube((8, 8), 4, b"".join(layer(j) for j in range(3, 9)))
        else:
            texture = ctx.texture((8, 8), 4, bytes(draw.rgba))
        texture.filter = (gl.NEAREST, gl.NEAREST)
        if mode not in (3, 11, 12, 14, 18):
            texture.repeat_x = texture.repeat_y = False
        texture.use(i)
        textures.append(texture)
        shader[f"tex{i}"].value = i
    attributes = []
    for j in range(16):
        name = f"v{j}_in"
        if name not in shader:
            continue
        data = bytearray()
        current = [0, 0, 0, 1]
        for k, v in enumerate(draw.vertices):
            value = v[j]
            if draw.source == 2 and k >= len(draw.indices):
                break
            if draw.source == 2 and j:
                if draw.indices[k] & (1 << j):
                    current = value
                value = current
            if j == 0:
                value = [value[0] + draw.transforms[12], *value[1:]]
            data.extend(struct.pack("<4f", *value))
        attributes.append((ctx.buffer(data), "4f", name))
    mode = (None, gl.POINTS, gl.LINES, gl.LINE_LOOP, gl.LINE_STRIP, gl.TRIANGLES,
            gl.TRIANGLE_STRIP, gl.TRIANGLE_FAN, gl.TRIANGLE_FAN, gl.TRIANGLE_STRIP, gl.TRIANGLE_FAN)[draw.primitive]
    index = None
    if draw.source == 1:
        index = ctx.buffer(b"".join(struct.pack("<H", v-1) for v in draw.indices))
    vao = ctx.vertex_array(shader, attributes, index, index_element_size=2)
    ctx.depth_func = ">" if draw.reversed else "<"
    target.clear((12+serial%61) / 255, 26/255, 52/255, 1, depth=1-draw.reversed)
    vao.render(mode, vertices=len(draw.indices))
    raw = target.read(components=4)
    vao.release()
    if index:
        index.release()
    for buffer, _, _ in attributes:
        buffer.release()
    for texture in textures:
        texture.release()
    shader.release()
    return raw


def clip_control():
    # Match d3d8_gl.c, including the direction of half-open line segments.
    if sys.platform == "win32":
        lookup = ctypes.windll.opengl32.wglGetProcAddress
        lookup.restype = ctypes.c_void_p
        address = lookup(b"glClipControl")
        if not address:
            sys.exit("Missing glClipControl")
        control = ctypes.WINFUNCTYPE(None, ctypes.c_uint, ctypes.c_uint)(address)
    else:
        control = ctypes.CDLL("libGL.so.1").glClipControl
        control.restype = None
    control(0x8ca2, 0x935f)  # GL_UPPER_LEFT, GL_ZERO_TO_ONE


def compare(directory, path, draws, frames):
    import moderngl

    helper = directory / ("gl_reference.exe" if sys.platform == "win32" else "gl_reference")
    sources = subprocess.check_output([helper, "--draws", path], text=True, timeout=30).split("// draw\n")[1:]
    if len(sources) != len(draws):
        sys.exit("Incomplete GL reference")
    options = {"backend": "egl"} if sys.platform == "linux" else {}
    with moderngl.create_standalone_context(require=450, **options) as ctx:
        target = ctx.simple_framebuffer((WIDTH, HEIGHT), components=4)
        target.use()
        clip_control()
        ctx.enable(moderngl.DEPTH_TEST)
        errors = 0
        for i, (draw, shaders) in enumerate(zip(draws, sources)):
            try:
                gl = reference(ctx, target, draw, shaders, i)
            except Exception as e:
                print(draw.name, e)
                errors += 1
                continue
            vk = frames[i*FRAME:(i+1)*FRAME]
            if gl != vk:
                j = next(j for j, (a, b) in enumerate(zip(gl, vk)) if a != b)
                print(f"{draw.name} ({j//4%256}, {j//1024}) channel {j%4}: GL {gl[j]}, Vulkan {vk[j]}")
                errors += 1
        if errors:
            sys.exit(f"{errors} GL differences")
        print(f"verified {len(draws)} differential draws, every RGBA byte matched")


def check_invalid(run, path, output, draw):
    original = draw.record()
    samples = [b"", original[:-1], original + b"0"]
    for field, value in ((0, 0), (1, 3), (2, 8), (3, 9), (4, 0x43), (5, 13),
                         (8, 137), (11, 8), (12, 9), (15, 3 << 20)):
        data = original.copy()
        struct.pack_into("<I", data, 4*field, value)
        samples.append(data)
    indexed = Draw("outside range", source=1)
    indexed.indices[0] = 7
    immediate = Draw("missing position", source=2)
    immediate.indices[2] = 0
    samples.extend([indexed.record(), immediate.record()])
    for data in samples:
        path.write_bytes(data)
        run("--draws", path, "--capture", output, failure="Invalid draw batch")
    if output.exists():
        sys.exit("Invalid batch opened the capture")


def check_pixels(directory, draws, frames, save_png):
    if len(frames) != len(draws) * FRAME:
        sys.exit("Short readback")
    projected = []
    for i, draw in enumerate(draws):
        pixels = frames[i*FRAME:(i+1)*FRAME]
        clear = bytes([12 + i%61, 26, 52, 255])
        blank = draw.name in ("kill", "depth 0 0", "depth 1 0")
        if (pixels == clear * (WIDTH*HEIGHT)) != blank:
            sys.exit(f"Unexpected coverage in {draw.name}")
        if draw.name.startswith("texture "):
            rows = [b"".join(draw.rgba[j:j+4] * 32 for j in range(y,y+32, 4)) for y in range(0, 256, 32)]
            if pixels != b"".join(row * 16 for row in rows):
                sys.exit(f"Incorrect RGBA conversion in {draw.name}")
        if draw.name.startswith("projected "):
            projected.append(pixels[64*1024+256:64*1024+768])
        if draw.name in ("projected 0", "stage 7", "texture 0x0f", "program 58"):
            name = draw.name.replace(" ", "-")
            save_png(directory / f"draw-{name}.png", pixels, WIDTH, HEIGHT)
    # Clear colour depends on the submission. Compare one covered row across the two depths.
    if projected[0] != projected[1] or projected[0] == projected[3]:
        sys.exit("Vertex constant update or reversed projection failed")
    if not (frames[:FRAME] == frames[3*FRAME:4*FRAME] and
            len({frames[i*FRAME:(i+1)*FRAME] for i in (0, 6, 7, 8)}) == 4):
        sys.exit("Failed to retain or refresh a slot's resources")
    print("verified texture conversion, coverage, changing constants, vertices and texels")


def check(run, save_png):
    directory = Path(sys.argv[1]).parent
    draws = list(cases(directory))
    counts = [sum(d.diagnostic for d in draws)]
    counts.extend(sum(d.name.startswith(prefix) for d in draws) for prefix in ("vertex ", "texture ", "stage ", "primitive "))
    if counts != [67, 19, 54, 18, 30]:
        sys.exit(f"Check shader, declaration, texture, stage and primitive coverage: {counts}")
    with TemporaryDirectory(dir=directory) as temp:
        path, output = Path(temp) / "draws.bin", Path(temp) / "capture.rgba"
        check_invalid(run, path, output, draws[0])
        path.write_bytes(b"".join(draw.record() for draw in draws))
        result = run("--validate", "--draws", path, "--capture", output)
        stats = re.search(r"read back (\d+) draws, uploads (\d+) states (\d+) geometries (\d+) textures", result)
        if not stats or int(stats[1]) != len(draws) or not all(3 < int(n) < len(draws) for n in stats.groups()[1:]):
            sys.exit("No independent resource reuse")
        print(stats[0])
        frames = output.read_bytes()
        check_pixels(directory, draws, frames, save_png)
        if "--gl" in sys.argv:
            compare(directory, path, draws, frames)
