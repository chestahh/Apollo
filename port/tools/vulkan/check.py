"""Run the desktop Vulkan probe against the installed 32-bit driver."""

from hashlib import sha256
from pathlib import Path
import re
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import zlib


def run(*args, failure=None):
    result = subprocess.run([Path(sys.argv[1]), *args], timeout=60, text=True,
                            capture_output=True, errors="replace")
    output = result.stdout
    print("$ vulkan_probe", *args)
    if "--validate" in args and failure != "usage:" and "validation errors: 0\n" not in output:
        sys.exit(f"Missing or failed validation\n{output}{result.stderr}")
    if failure:
        if ("--nv2a" in args or "--draws" in args) and "Vulkan loader" in output:
            sys.exit("Invalid NV2A input reached Vulkan")
        if result.returncode != 1 or failure not in result.stderr or "verified " in output:
            sys.exit(f"Expected rejection containing {failure!r}\n{output}{result.stderr}")
        print(f"Rejected as expected ({failure})")
    elif result.returncode:
        sys.exit(f"Vulkan check failed ({result.returncode})\n{output}{result.stderr}")
    elif "--list" in args:
        print(output, end="")
    else:
        for line in output.splitlines():
            if line.startswith(("selected", "verified", "validation errors")):
                print(line)
    if not failure and result.stderr:
        print(result.stderr, file=sys.stderr, end="")
    return output


def png_chunk(kind, data):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def check_capture(mode, frames):
    directory = Path(sys.argv[1]).parent
    with TemporaryDirectory(dir=directory) as temp:
        capture = Path(temp) / "frame.rgba"
        output = run("--validate", "--" + mode, "--frames", str(frames), "--capture", str(capture))
        pixels = capture.read_bytes()
    width, height = 256, 128
    if (f"verified {frames} {mode} frames at {width}x{height}, every RGBA pixel matched" not in output
            or len(pixels) != width * height * 4):
        sys.exit(f"Incomplete {mode} readback")

    background = bytes((12, 26, 52, 255))
    if mode == "clear":
        if pixels != background * (width * height):
            sys.exit("Unexpected clear colour")
    else:
        # Check independent row spans, orientation and one interpolated colour.
        covered = 0
        for y in range(height):
            span = 191 - 2 * (y - 16) if 16 <= y < 112 else 0
            for x in range(width):
                offset = 4 * (width * y + x)
                inside = pixels[offset:offset + 4] != background
                if inside != (32 <= x < 32 + span):
                    sys.exit(f"Wrong triangle coverage at ({x}, {y})")
                covered += inside
        offset = 4 * (width * 16 + 32)
        if covered != 9216 or pixels[offset:offset + 4] != bytes((112, 41, 235, 255)):
            sys.exit("Unexpected triangle area or vertex colour")

    save_png(directory / (mode + ".png"), pixels, width, height)


def save_png(path, pixels, width, height):
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    rows = b"".join(b"\0" + pixels[i:i + width * 4] for i in range(0, len(pixels), width * 4))
    png = (b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", header)
           + png_chunk(b"IDAT", zlib.compress(rows)) + png_chunk(b"IEND", b""))
    path.write_bytes(png)
    print(f"{path.stem} RGBA SHA-256 {sha256(pixels).hexdigest()}")


def check_depth():
    directory = Path(sys.argv[1]).parent
    first = run("--validate", "--depth", "--frames", "1")
    selection = re.search(r"selected device (\d+),", first)
    if not selection:
        sys.exit("No adapter selected for depth tests")
    device = selection[1]
    inventory = first.partition(f"device {device}: ")[2].partition("\ndevice ")[0]
    supported = re.search(r"depth fixture sample mask=(\w+)", inventory)
    if not supported:
        sys.exit(f"Missing sample counts for device {device}")
    mask = int(supported[1], 0)
    if not mask & 1:
        sys.exit("Selected adapter lacks single-sample attachments")

    for samples in (1, 2, 4, 8):
        args = ("--validate", "--device", device, "--samples", str(samples))
        if not mask & samples:
            run(*args, "--depth", failure="No compatible Vulkan device")
            print(f"Skipped unsupported {samples}x coverage")
            continue
        with TemporaryDirectory(dir=directory) as temp:
            capture = Path(temp) / "frame.rgba"
            forward = None
            for mode, direction in (("--depth", "forward"), ("--reversed-depth", "reversed")):
                output = run(*args, mode, "--resize", "--frames", "48", "--capture", str(capture))
                if (selection[0] not in output or "verified 45 slot resizes" not in output or
                        f"verified 48 {direction} depth/stencil frames at {samples}x" not in output):
                    sys.exit("Incomplete depth or resize run")
                pixels = capture.read_bytes()
                capture.unlink()
                if len(pixels) != 256 * 128 * 4:
                    sys.exit("Wrong depth capture size")
                if forward is None:
                    forward = pixels
                elif pixels != forward:
                    sys.exit("Reversed depth changed the resolved frame")

        # The right edge contains one cyan sample at each multisample count.
        offset = (64 * 256 + 160) * 4
        edge = {1: (248, 120, 48, 255), 2: (148, 172, 124, 255),
                4: (198, 146, 86, 255), 8: (223, 133, 67, 255)}[samples]
        if pixels[offset:offset + 4] != bytes(edge):
            sys.exit(f"Incorrect {samples}x resolve")
        save_png(directory / f"depth-{samples}x.png", pixels, 256, 128)


def check_gl(directory, captures):
    import moderngl

    options = {"backend": "egl"} if sys.platform == "linux" else {}
    with moderngl.create_standalone_context(require=450, **options) as ctx:
        print("OpenGL", ctx.info["GL_RENDERER"], ctx.info["GL_VERSION"])
        target = ctx.simple_framebuffer((256, 128), components=4)
        target.use()
        # The GL context reads rows from the bottom. The UV origin is at the top.
        vertices = (1, 1, 1, 0, -1, 1, 0, 0, -1, -1, 0, 1, 1, -1, 1, 1)
        stream = ctx.buffer(struct.pack("<16f", *vertices))
        indices = ctx.buffer(struct.pack("<6H", 2, 3, 1, 1, 3, 0))
        helper = directory / ("gl_reference.exe" if sys.platform == "win32" else "gl_reference")
        for name, pixels in captures.items():
            draw = directory / (("modulate" if name == "soft" else name) + ".bin")
            source = subprocess.check_output([helper, draw], text=True, timeout=10)
            vertex, fragment = source.split("\n// fragment\n")
            if name == "soft":
                fragment = Path(__file__).with_name("soft.frag").read_text()
                fragment = fragment.replace('#include "shadow_filter.glsl"',
                                            (directory / "shadow_filter.glsl").read_text())
                data = struct.pack("<64f", *([0.75] * 32 + [0] * 32)) * 64
                texture = ctx.texture((64, 64), 1, data, dtype="f4")
            else:
                data = bytes(value for y in range(8) for x in range(8)
                             for value in (32 + x * 28, 16 + y * 32, 80, 255 - 8 * x - y))
                texture = ctx.texture((8, 8), 4, data)
            texture.filter = (moderngl.NEAREST, moderngl.NEAREST)
            texture.repeat_x = texture.repeat_y = False
            texture.use(0)
            shader = ctx.program(vertex_shader=vertex, fragment_shader=fragment)
            constants = [0.0] * (4 * shader["c"].array_length)
            constants[:16] = [0.75, 0, 0, 0.125, 0, 0.5, 0, -0.25, 0, 0, 0, 0.5, 0, 0, 0, 1]
            constants[58 * 4:60 * 4] = [128, -64, 1, 0, 127.5, 63.5, 0, 0]
            shader["c"].write(struct.pack(f"<{len(constants)}f", *constants))
            shader["viewport_scale"].value = (128, -64, 1, 0)
            shader["viewport_offset"].value = (128, 64, 0, 0)
            if name != "soft":
                shader["texture_scale"].write(struct.pack("<4f", 1, 1, 1, 1) * shader["texture_scale"].array_length)
            if "ps_final_c0" in shader:
                shader["ps_final_c0"].value = (0.5, 1, 0.75, 0)
            vao = ctx.vertex_array(shader, [(stream, "2f 2f", "v0_in", "v8_in")], indices, index_element_size=2)
            target.clear(12 / 255, 26 / 255, 52 / 255, 1)
            vao.render()
            raw = target.read(components=4)
            gl = b"".join(raw[i:i + 1024] for i in range(len(raw) - 1024, -1, -1024))
            if gl != pixels:
                i = next(i for i, (a, b) in enumerate(zip(gl, pixels)) if a != b)
                sys.exit(f"{name} ({i // 4 % 256}, {i // 1024}) channel {i % 4}: GL {gl[i]}, Vulkan {pixels[i]}")
            print(f"verified {name} GL and Vulkan match at every pixel")
            vao.release()
            shader.release()
            texture.release()


def check_nv2a():
    directory = Path(sys.argv[1]).parent
    modulate = directory / "modulate.bin"
    texture = directory / "texture.bin"
    swapped = directory / "swapped.bin"
    captures = {}
    with TemporaryDirectory(dir=directory) as temp:
        invalid = Path(temp) / "invalid.bin"
        original = modulate.read_bytes()
        for data in (original[:-1], original + b"0", bytes(4) + original[4:]):
            invalid.write_bytes(data)
            run("--nv2a", str(invalid), failure="invalid NV2A draw")
        words = list(struct.unpack("<32I", original))
        words[6] = words[2]
        invalid.write_bytes(struct.pack("<32I", *words))
        run("--nv2a", str(invalid), failure="repeated position row")
        # MAC, row, source register, output mask, UV input, relative addressing and END.
        for index, bit in ((2, 21), (6, 20), (11, 26), (16, 12), (18, 9), (24, 1), (28, 0),
                           (29, 5), (30, 24), (31, 8)):
            words = list(struct.unpack("<32I", original))
            words[index] ^= 1 << bit
            invalid.write_bytes(struct.pack("<32I", *words))
            run("--nv2a", str(invalid), failure="unsupported NV2A" if index < 29 else "unsupported texture")

        # Fail after decoding every vertex row, with a different program already loaded.
        invalid.write_bytes(original[:-4] + bytes(4))
        test = directory / ("nv2a_test.exe" if sys.platform == "win32" else "nv2a_test")
        result = subprocess.run([test, swapped, invalid], text=True, capture_output=True, timeout=10)
        if result.returncode or "unsupported texture" not in result.stderr:
            sys.exit(f"Failed to reject a replacement draw safely\n{result.stderr}")
        run("--nv2a", str(swapped), "--nv2a", str(invalid), failure="unsupported texture")
        run("--nv2a", str(swapped), "--nv2a", str(texture), "--nv2a", str(modulate), failure="usage:")
        capture = Path(temp) / "frame.rgba"
        for name in ("reference", "modulate", "texture", "swapped", "soft"):
            args = ["--" + name] if name in ("reference", "soft") else ["--nv2a", str(directory / (name + ".bin"))]
            output = run("--validate", *args, "--frames", "67", "--capture", str(capture))
            expected = ("verified 67 NV2A frames, pipeline misses=1 hits=66" if "--nv2a" in args
                        else f"verified 67 {name} frames at 256x128, every RGBA pixel matched")
            if expected not in output:
                sys.exit(f"Incomplete {name} run or incorrect pipeline reuse")
            pixels = capture.read_bytes()
            capture.unlink()
            if len(pixels) != 256 * 128 * 4:
                sys.exit(f"Incomplete {name} capture")
            if name == "reference":
                reference = pixels
            else:
                captures[name] = pixels
                save_png(directory / (name + ".png"), pixels, 256, 128)
        if captures["modulate"] != reference:
            sys.exit("The runtime shaders differ from the offline GLSL reference")
        for other, misses in ((modulate, 1), (texture, 2), (swapped, 2)):
            output = run("--validate", "--nv2a", str(modulate), "--nv2a", str(other), "--frames", "128")
            if f"verified 128 NV2A frames, pipeline misses={misses} hits={128 - misses}" not in output:
                sys.exit("Incorrect shader key")
    if "--gl" in sys.argv:
        check_gl(directory, captures)


def main():
    for args in (("--frames", "0"), ("--frames", "4294967296"), ("--device", "-1"),
                 ("--clear", "--capture", "--validate"), ("--clear", "--capture", ""),
                 ("--list", "--device", "0"), ("--clear", "--triangle"),
                 ("--list", "--triangle"), ("--capture", "invalid"), ("--resize",),
                 ("--depth", "--reversed-depth"), ("--depth", "--samples", "3"),
                 ("--samples", "4", "--triangle"), ("--soft", "--reference"),
                 ("--nv2a", "--validate"), ("--nv2a",), ("--reference", "--resize")):
        run(*args, failure="usage:")

    devices = run("--list")
    if "device 0:" not in devices or "selected device" in devices:
        sys.exit("Expected an inventory without queue selection")
    run("--validate", "--device", "4294967294", failure="No Vulkan device at index")

    automatic = run("--validate")
    match = re.search(r"selected device (\d+), graphics family (\d+), queue 0", automatic)
    if not match or "verified 9 submissions across 3 slots" not in automatic:
        sys.exit("Automatic selection or the default submission count failed")

    # Stop before filling the slots, reuse just one, then wrap many times.
    for frames in (1, 4, 4096):
        output = run("--validate", "--device", match[1], "--frames", str(frames))
        if match[0] not in output or f"verified {frames} submissions across 3 slots" not in output:
            sys.exit(f"Failed to reuse the selected device for {frames} submissions")

    check_capture("clear", 65)
    check_capture("triangle", 4096)
    check_depth()
    check_nv2a()
    sys.dont_write_bytecode = True
    import draws
    draws.check(run, save_png)

    result = subprocess.run([Path(sys.argv[2])], timeout=60, text=True, capture_output=True,
                            errors="replace")
    if result.returncode:
        sys.exit(f"Failure cleanup check failed\n{result.stdout}{result.stderr}")
    print("Verified locks, mirror reuse, allocation limits, pipeline and resize rollback, submission failures and simulated device loss")


if __name__ == "__main__":
    main()
