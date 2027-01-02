"""Compare two runs of each build_capture.py executable with local game data."""

import argparse
from collections import Counter, defaultdict
from hashlib import sha256
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import zlib
from tempfile import TemporaryDirectory


def loading_pattern():
    """A 24-bit TGA with edges and gradients so missing feedback cannot hide in black."""
    header = struct.pack("<BBB9xHHBB", 0, 0, 2, 320, 240, 24, 0)
    return header + bytes(c for y in range(240) for x in range(320)
                          for c in (x % 256, y, 255 if (x // 32 + y // 24) % 2 else 0))


def capture(exe, maps, output, vulkan, level, pacing=False, long_pacing=False, transitions=False,
            scene=None, players=1, fire=False, lighting=None, redraw=False, soft=None, fixtures=False, flashlight=False,
            sun=False, distant=False, tint=True, detail=12, cheaper=False, scope=False, display=None,
            settings=None, cycle=False, save=None):
    output.mkdir()
    with TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "maps").mkdir()
        game = root / exe.name
        shutil.copy2(exe, game)
        for name in ("SDL3.dll", "libSDL3.so.0", "talking-timer.bin"):
            if (exe.parent / name).is_file():
                shutil.copy2(exe.parent / name, root / name)
        if vulkan:
            shutil.copy2(exe.parent / "vulkan-shaders.bin", root)
        for name in ("ui.map", (scene or "bloodgulch") + ".map"):
            shutil.copy2(maps / name, root / "maps" / name)
        (root / "maps" / "loading.tga").write_bytes(loading_pattern())
        if transitions and scene:
            shutil.copy2(maps / "bloodgulch.map", root / "maps" / "bloodgulch.map")
        if level:
            name = scene or "bloodgulch"
            folder = "" if name in ("a30", "b30", "c40") else "test\\"
            split = f"player_spawn_count {players}\n" if players > 1 else ""
            (root / "init.txt").write_text(f"{split}map_name levels\\{folder}{name}\\{name}\n")
        env = {k: v for k, v in os.environ.items() if not k.startswith("HALO_")}
        env.update(HALO_DATA_ROOT=tmp, HALO_SAVE_ROOT=str(save or root), HALO_LOG_ROOT=tmp,
                   HALO_NET_ONLINE="false", HALO_NET_JOIN_FROM_CLIPBOARD="false",
                   HALO_NET_ALLOW_UPNP="false", HALO_COMMUNITY_MAPS_ONLINE="false",
                   HALO_NET_PUBLIC_LOBBY="false", HALO_NET_ADDRESS="127.0.0.1",
                   HALO_NET_BROADCAST="127.0.0.2", HALO_UPDATE_AUTO="false", HALO_DISCORD_APPLICATION="",
                   HALO_HIDDEN_WINDOW="1", HALO_DISPLAY_MODE="windowed", HALO_WINDOW_SIZE="640x480",
                   HALO_FIXED_STEP="1", HALO_NO_VSYNC="1", HALO_MAX_FPS="30", HALO_EXIT_AFTER="45",
                   HALO_GPU_STATS="1", HALO_NVIDIA_THREADING="on", HALO_RENDERER="vulkan" if vulkan else "opengl",
                   HALO_SCREENSHOT_DIR=str(output), HALO_SCREENSHOT_EVERY="20", SDL_AUDIO_DRIVER="dummy")
        if scene:
            env.update(HALO_SHADOW_RESOLUTION="1024", HALO_SHADOW_MAP_REUSE="true", HALO_MODERN_SHADOWS="off")
        if lighting:
            for setting in ("PLASMA_OCCLUSION", "JACKAL_SHIELD_LIGHTING", "WEAPON_GLOW", "VEHICLE_LIGHTING",
                            "WORLD_LIGHTING", "NEEDLER_LIGHTING", "AMMO_COUNTER_LIGHTING", "FUEL_ROD_LIGHTING",
                            "COVENANT_SHIELD_LIGHTING", "MUZZLE_LIGHTING", "PLASMA_LIGHTING", "SHIELD_GLOW"):
                env["HALO_" + setting] = "true"
            env["HALO_PER_PIXEL_LIGHTING"] = "false" if lighting == "vertex" else "true"
            if lighting in ("hard", "vehicle", "camouflage"):
                env["HALO_MODERN_SHADOWS"] = "hard"
            if soft:
                env.update(HALO_MODERN_SHADOWS="soft", HALO_SOFT_SHADOW_FILTER=soft)
            env["HALO_ENVIRONMENT_FIXTURES"] = "true" if fixtures else "false"
            if sun:
                env["HALO_CAPTURE_SUN"] = "1"
                env.update(HALO_ENVIRONMENT_SUN="true", HALO_ENVIRONMENT_DISTANT_SUN="true" if distant else "false",
                           HALO_SUN_COLOUR_TINT="true" if tint else "false", HALO_SUN_SHADOW_DETAIL_RANGE=str(detail),
                           HALO_NEAR_SHADOW_FILTER="cheaper" if cheaper else "default")
                if scope:
                    env["HALO_CAPTURE_SCOPE"] = "1"
            if flashlight:
                env["HALO_CAPTURE_FLASHLIGHT"] = "1"
                if sun:
                    env["HALO_FLASHLIGHT_EXTRA_SLOT"] = "true"
            if lighting in ("vehicle", "camouflage"):
                env["HALO_CAPTURE_ACTOR"] = lighting
            if redraw:
                env["HALO_CAPTURE_REDRAW"] = "1"
        if fire:
            env["HALO_CAPTURE_FIRE"] = "1"
        if settings is not None:
            config = root / "config.toml"
            config.write_bytes(settings)
            env["HALO_CONFIG_FILE"] = str(config)
        if cycle:
            env["HALO_CAPTURE_CYCLE"] = "1"
        if display is not None:
            env["HALO_CAPTURE_POST"] = "1"
            # A late visibility count changes subsequent flare intensities.
            # Finish each frame before comparing the next tick. Pacing runs
            # use the player's queue depth and never wait for a capture.
            if not pacing:
                env["HALO_FRAMES_IN_FLIGHT"] = "1"
            for setting, value in display.items():
                env["HALO_" + setting.upper()] = value
        if transitions:
            env.update(HALO_CAPTURE_TRANSITIONS="1", HALO_CUSTOM_EDITION_DISCOVERY="false",
                       HALO_EXIT_AFTER="80")
        if pacing:
            env.update(HALO_SCREENSHOT_EVERY="0", HALO_MAX_FPS="-1", HALO_EXIT_AFTER="90")
            if long_pacing:
                env["HALO_CAPTURE_LONG_PACING"] = "1"
            env.pop("VK_INSTANCE_LAYERS", None)
            env.pop("VK_LAYER_ENABLES", None)
        elif vulkan:
            env["VK_INSTANCE_LAYERS"] = "VK_LAYER_KHRONOS_validation"
            env["VK_LAYER_ENABLES"] = "VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT"
        if transitions and display is not None:
            env["HALO_EXIT_AFTER"] = "200"
        with (output / "run.log").open("wb") as log_file:
            result = subprocess.run([game], cwd=root, env=env, stdout=log_file,
                                    stderr=subprocess.STDOUT, timeout=240 if transitions and display is not None else 100,
                                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        log = (output / "run.log").read_bytes()
        if (root / "debug.txt").exists():
            shutil.copy2(root / "debug.txt", output)
        result.check_returncode()
        if any(s in log for s in (b"VUID-", b"SYNC-HAZARD", b"Validation Error", b"crash:")):
            raise RuntimeError(f"Renderer error. See {output / 'run.log'}")
        if (b"Vulkan 1.3 on " if vulkan else b"OpenGL 4.") not in log or (
                b"OpenGL 4." if vulkan else b"Vulkan 1.3 on ") in log:
            raise RuntimeError(f"Unexpected renderer. See {output / 'run.log'}")
        if (os.name == "nt" and not vulkan and re.search(rb"OpenGL 4\.[^\n]*NVIDIA", log)
                and (b"NVIDIA profile: read back before OpenGL initialisation" not in log or
                     b"NVIDIA threading: requested Forced On, On at driver startup" not in log)):
            raise RuntimeError(f"NVIDIA driver threading was not enabled. See {output / 'run.log'}")
        if cycle:
            shutil.copy2(config, output / "saved.toml")
        if display is not None and not transitions:
            screenshots = list((root / "screenshots").glob("*.png"))
            if len(screenshots) != 1:
                raise RuntimeError(f"Expected one screenshot. See {output / 'run.log'}")
            shutil.copy2(screenshots[0], output / "screenshot.png")
        if transitions:
            menus = re.findall(rb"transition \d+ menu (\d+)", log)
            debug = (output / "debug.txt").read_bytes()
            if menus != b"0 0 1 1 0 1".split() or b"custom edition: refused 'custom_maps\\missing'" not in debug:
                raise RuntimeError(f"Failed map transition. See {output}")


def samples(directory, *, loading=True):
    records = {}
    log = (directory / "run.log").read_bytes()
    for frame, tick, seeds, feedback in re.findall(
            rb"capture (\d+) tick (-?\d+) seeds ([0-9a-f]+ [0-9a-f]+) feedback ([01])", log):
        tick = int(tick)
        if tick in records or (tick < 0) != (feedback == b"1"):
            raise RuntimeError(f"Unexpected capture at tick {tick} in {directory}")
        records[tick] = seeds, directory / f"frame{int(frame):05}.bmp"
    if not loading:
        # A warm launch can finish loading before the first feedback draw.
        records = {tick: value for tick, value in records.items() if tick >= 0}
    if list(records) != ([-1, -2, 60, 100, 140] if loading else [60, 100, 140]):
        raise RuntimeError(f"Missing capture points in {directory}. Use build_capture.py and check the log.")
    return records


def rgb(path, size=(640, 480), minimum_colours=16):
    if not path.is_file():
        raise RuntimeError(f"Missing {path}. Check the run log and capture duration.")
    data = path.read_bytes()
    offset = struct.unpack_from("<I", data, 10)[0]
    width, height, planes, bits = struct.unpack_from("<iiHH", data, 18)
    if data[:2] != b"BM" or (width, abs(height), planes) != (*size, 1) or bits not in (24, 32):
        raise ValueError(f"Unexpected capture format in {path}")
    stride = width * (bits // 8)
    rows = [data[offset + i * stride:offset + (i + 1) * stride] for i in range(abs(height))]
    if height > 0:
        rows.reverse()
    pixels = b"".join(rows)
    if len(pixels) != stride * abs(height) or len(set(pixels[::bits // 8])) < minimum_colours:
        raise ValueError(f"Missing or blank image in {path}")
    return [pixels[i::bits // 8] for i in range(3)]


def compare(reference, candidate):
    left, right = rgb(reference), rgb(candidate)
    maximum = bytearray(640 * 480)
    total = 0
    for a, b in zip(left, right):
        for i, (x, y) in enumerate(zip(a, b)):
            difference = abs(x - y)
            total += difference
            if difference > maximum[i]:
                maximum[i] = difference
    return total / (len(maximum) * 3), max(maximum), len(maximum) - maximum.count(0), sum(x > 4 for x in maximum)


def check_pacing(args, output):
    count = 6000 if args.long_pacing else 300
    for n in (1, 2):
        runs = [("gl", args.opengl), ("vk", args.vulkan)]
        if n == 2:
            runs.reverse()
        for api, exe in runs:
            directory = output / f"bloodgulch-{api}-{n}"
            capture(exe, args.maps, directory, api == "vk", True, pacing=True, long_pacing=args.long_pacing)
            log = (directory / "run.log").read_bytes()
            times = sorted(int(t) / 1e6 for t in re.findall(rb"frame interval (\d+) ns", log))
            if len(times) != count or not times[0]:
                raise RuntimeError(f"Invalid frame intervals in {directory}")
            print(f"{api} run {n}  {1000 * count / sum(times):.1f} FPS  "
                  f"p50 {times[count // 2 - 1]:.3f}  p95 {times[count * 95 // 100 - 1]:.3f}  "
                  f"p99 {times[count * 99 // 100 - 1]:.3f}  "
                  f"max {times[-1]:.3f} ms", flush=True)


def visibility(directory):
    # A slot hashes a process address. Compare complete per-slot histories,
    # keeping duplicates, rather than matching the slot numbers across runs.
    history = defaultdict(list)
    log = (directory / "run.log").read_bytes()
    for record in re.findall(rb"visibility (-?\d+ \d+ \d+ \d+ \d+)", log):
        tick, slot, ended, counted, pixels = map(int, record.split())
        history[slot].append((tick, ended, counted, pixels))
    return Counter(tuple(values) for values in history.values())


def stages(directory, players, frames=1, post=False):
    from build_capture import PASSES, POST_PASSES

    images = {}
    views = defaultdict(list)
    paths = [path for path in directory.glob("p*") if path.suffix in (".rgba", ".half")]
    for path in sorted(paths):
        number, target, window, stage, size = path.stem.split("-")
        width, height = map(int, size.split("x"))
        stride = 4 if path.suffix == ".rgba" else 8
        if number != f"p{len(images):03}" or path.stat().st_size != width * height * stride:
            raise RuntimeError(f"Missing or incomplete capture at {path}")
        images[path.name] = sha256(path.read_bytes()).digest()
        views[int(target), int(window)].append(stage)
    expected = list(PASSES.values())
    primary = expected.copy()
    if post:
        index = primary.index("interface")
        primary[index:index] = POST_PASSES.values()
    if (any(labels != (expected if target else primary) * frames for (target, _), labels in views.items()) or
            {window for target, window in views if not target} != set(range(players))):
        raise RuntimeError(f"Missing pass or view in {directory}. Build with --effects.")
    return images


def check_coverage(directory, images, fire, players, lighting):
    def changed(before, after, window):
        def passes(stage):
            return [value for name, value in images.items() if f"-0-{window}-{stage}-" in name]
        return all(a != b for a, b in zip(passes(before), passes(after), strict=True))

    if players > 1 or lighting == "vehicle":
        if not any(changed("lightmaps", "shadows", i) for i in range(players)):
            raise RuntimeError(f"No shadow on the ground in {directory}")
    if fire:
        counts = re.findall(rb"particle sprites (\d+)", (directory / "run.log").read_bytes())
        if not any(map(int, counts)):
            raise RuntimeError(f"No particle sprites in {directory}")
        for before, after in (("diffuse", "decals"), ("water", "transparent"), ("interface", "flash")):
            if not changed(before, after, 0):
                raise RuntimeError(f"Inactive {after} pass in {directory}")


def check_spots(directory, log, redraw, expected, fixture, flashlight):
    sources = re.findall(rb"spot source (\d+) (\d+) ([^\r\n]+)", log)
    layers = Counter(map(int, re.findall(rb"spot layer (\d+)", log)))
    slots = Counter(int(slot) for _, slot, _ in sources)
    if any(value != expected for value, _, _ in sources):
        raise RuntimeError(f"Unexpected spot filter in {directory}")
    if bool(slots[2]) != flashlight or layers[4] != slots[2]:
        raise RuntimeError(f"Unexpected flashlight coverage in {directory}")
    if bool(slots[0] + slots[1]) != fixture:
        raise RuntimeError(f"Unexpected fixture coverage in {directory}")
    for i in (0, 1):
        if not slots[i]:
            continue
        static = layers[i + 2]
        if not layers[i] or not 0 < static <= slots[i] or (static == slots[i]) != redraw:
            raise RuntimeError(f"Check fixture depth reuse in {directory}")
    return sources


def check_sun(directory, log, redraw, expected, players, options):
    tiles = re.findall(rb"sun tiles (\d+) (\d+) (\d+) (\d+) (\d+)", log)
    poses = re.findall(rb"sun pose (\d+) (\d+) (\d+)", log)
    projections = re.findall(rb"sun projection (\d+)", log)
    if not options:
        if tiles or poses or projections:
            raise RuntimeError(f"Unexpected sunlight in {directory}")
        return
    if len(tiles) != 140 * players or len(poses) != len(tiles) or projections != [b"1"] * len(tiles):
        raise RuntimeError(f"Missing sun projection in {directory}")
    required = 7 if options["distant"] else 5
    cached = retained = False
    history = []
    for (mode, mask, written, sky, contact), (ready, reused, detail) in zip(tiles, poses):
        if mode != expected or int(mask) != required or ready != b"1" or not int(detail):
            raise RuntimeError(f"Unexpected sun filter or missing shadow tile in {directory}")
        if bool(int(contact)) == options.get("cheaper", False):
            raise RuntimeError(f"Unexpected sun contact map in {directory}")
        cached |= int(written) != required
        retained |= bool(int(reused))
        history.append((mode, mask, sky, contact, detail))
    if (redraw and (cached or retained)) or (not redraw and players == 1 and not (cached and retained)):
        raise RuntimeError(f"Unexpected sun shadow reuse in {directory}")
    if options.get("scope"):
        focus = {int(t): float(distance) for t, distance in re.findall(rb"sun focus (\d+) ([^\r\n]+)", log)}
        if focus.get(60) != 0 or not focus.get(100, 0) > 0 or focus.get(140) != 0:
            raise RuntimeError(f"Missing sun focus transition in {directory}")
        return history, focus
    return history


def check_cubes(directory, redraw, mode, players, soft, fixture=False, flashlight=False, sun=None):
    log = (directory / "run.log").read_bytes()
    if b"cannot compile" in log or b"cannot link" in log:
        raise RuntimeError(f"Shadow capture used a shader fallback in {directory}")
    cubes = [tuple(map(int, row)) for row in re.findall(rb"local cube (\d+) (\d+) (\d+) (\d+)", log)]
    lights = re.findall(rb"cube light (\d+) ([^\r\n]+)", log)
    expected = {None: b"0", "fast": b"1", "pcss": b"2"}[soft]
    if len(lights) != len(cubes) or any(value != expected for value, _ in lights):
        raise RuntimeError(f"Missing light or unexpected shadow filter in {directory}")
    if not all(valid for valid, _, _, _ in cubes) or not any(draws for _, draws, _, _ in cubes):
        raise RuntimeError(f"Missing local shadow casters or failed allocation in {directory}")
    faces = sum(n for _, _, n, _ in cubes)
    if (redraw or mode in ("hard", "fast", "pcss")) and (faces == 6 * len(cubes)) != redraw:
        raise RuntimeError(f"Unexpected local shadow face reuse in {directory}")
    if b"cutout caster" not in log:
        raise RuntimeError(f"No alpha-tested caster in {directory}")
    if mode == "vehicle" and b"vehicle caster" not in log:
        raise RuntimeError(f"No vehicle in the light's caster list in {directory}")
    views = sum(view for _, _, _, view in cubes)
    if players > 1 and not views:
        raise RuntimeError(f"No separate first-person depth cube in {directory}")
    print(f"{directory.name}  {faces}/{6 * len(cubes)} world faces drawn  {views} view cubes", flush=True)
    spots = check_spots(directory, log, redraw, expected, fixture, flashlight)
    return lights, spots, check_sun(directory, log, redraw, expected, players, sun)


def check_effects(args, output):
    failed = False
    lit_objects = set()
    mode = args.soft or args.spots or args.sun or args.scope
    soft = mode if mode != "hard" else None
    if args.scope:
        scenes = [("bloodgulch", 1, True, "vehicle", False, False, dict(distant=True, detail=12, scope=True))]
    elif args.sun:
        scenes = [
            ("bloodgulch", 1, True, "vehicle", False, False, dict(distant=False, detail=4, cheaper=True, tint=False)),
            ("bloodgulch", 1, True, "vehicle", False, False, dict(distant=True, detail=12)),
            ("bloodgulch", 1, True, "vehicle", True, True, dict(distant=True, detail=16)),
            ("bloodgulch", 2, True, "vehicle", False, False, dict(distant=True, detail=12)),
        ]
    elif args.spots:
        # Fixture Shadows also enables the flashlight. The indoor view
        # has no eligible fixture, so it exercises a single depth layer.
        scenes = [("bloodgulch", 1, True, "vehicle", True, False), ("bloodgulch", 1, True, "vehicle", True, True),
                  ("chillout", 1, True, "hard", False, True)]
    elif args.lighting or args.soft:
        modes = (args.soft, "camouflage") if args.soft else ("vertex", "pixel", "hard", "camouflage")
        scenes = [("chillout", 1, True, mode) for mode in modes]
        scenes.extend(("bloodgulch", n, True, "vehicle") for n in (1, 2))
        if not args.soft:
            scenes.append(("c40", 1, True, "pixel"))
    else:
        scenes = [(name, 1, False, None) for name in ("bloodgulch", "beavercreek", "chillout", "carousel",
                                                      "sidewinder", "a30", "b30", "c40")]
        scenes.extend(("bloodgulch", n, False, None) for n in (2, 3, 4))
        scenes.append(("chillout", 1, True, None))
    if not args.sun and not args.scope:
        if not args.spots:
            scenes = [(*scene, False, False) for scene in scenes]
        scenes = [(*scene, {}) for scene in scenes]
    for scene, players, fire, lighting, fixture, flashlight, sun in scenes:
        label = f"{scene}-{players}" + ("-fire" if fire else "")
        if lighting:
            label += "-" + lighting
        if fixture:
            label += "-fixture"
        if flashlight:
            label += "-beam"
        if sun:
            label += f"-sun-{sun['detail']}"
        print(label, sha256((args.maps / (scene + ".map")).read_bytes()).hexdigest(), flush=True)
        runs = []
        lights = None
        for api, exe in (("gl", args.opengl), ("vk", args.vulkan)):
            for n in (1, 2):
                directory = output / f"{label}-{api}-{n}"
                shadows = args.soft or lighting in ("hard", "vehicle", "camouflage")
                redraw = shadows and n == 2
                capture(exe, args.maps, directory, api == "vk", True, scene=scene, players=players, fire=fire,
                        lighting=lighting, redraw=redraw, soft=soft, fixtures=fixture or flashlight,
                        flashlight=flashlight, sun=bool(sun), **sun)
                if shadows:
                    current = check_cubes(directory, redraw, lighting, players, soft, fixture, flashlight, sun)
                    if lights is not None and current != lights:
                        raise RuntimeError(f"Shadow lights differ in {directory}")
                    lights = current
                images = stages(directory, players, 4 if sun else 1)
                check_coverage(directory, images, fire and scene == "chillout", players, lighting)
                runs.append((images, visibility(directory), samples(directory)))
        images, queries, pictures = runs[0]
        if lighting and scene == "chillout":
            objects = next(value for name, value in images.items() if "-0-0-objects-" in name)
            if objects in lit_objects:
                raise RuntimeError(f"No change in object lighting for {label}")
            lit_objects.add(objects)
        if scene == "c40" and (not queries or not any("-1-0-" in name for name in images)):
            raise RuntimeError(f"Missing secondary view or visibility tests in {label}")
        for i, (other, history, frames) in enumerate(runs[1:], 1):
            if any(frames[t][0] != pictures[t][0] for t in (60, 100, 140)):
                raise RuntimeError(f"Random streams differ in {label} run {i + 1}")
            differences = [name for name in sorted(images.keys() | other.keys()) if images.get(name) != other.get(name)]
            ticks = [t for t in (60, 100, 140) if rgb(frames[t][1]) != rgb(pictures[t][1])]
            if differences or ticks or history != queries:
                print(f"{label} run {i + 1}  first differing pass {next(iter(differences), None)}  "
                      f"differing frames {ticks}  visibility histories match {history == queries}", flush=True)
                failed = True
        print(f"{label}  {len(images)} passes  {sum(queries.values())} visibility histories", flush=True)
    if failed:
        raise SystemExit("The effects captures differ. Inspect the images and visibility logs before sign-off.")


def window_pixels(path):
    """Compare the visible channels in RGB order without losing precision."""
    width, height = map(int, path.stem.split("-")[-1].split("x"))
    data = path.read_bytes()
    stride = 8 if path.suffix == ".rgba16f" else 4
    if len(data) != width * height * stride:
        raise ValueError(f"Incomplete window capture in {path}")
    if path.suffix in (".rgba8", ".bgra8"):
        channels = [data[i::4] for i in range(3)]
        bits = 8
    elif path.suffix in (".rgb10", ".bgr10"):
        channels = [bytearray() for _ in range(3)]
        for (pixel,) in struct.iter_unpack("<I", data):
            for index, channel in enumerate(channels):
                channel.extend(struct.pack("<H", (pixel >> (index * 10)) & 1023))
        bits = 10
    elif path.suffix == ".rgba16f":
        channels = [data[i::8] + data[i + 1::8] for i in (0, 2, 4)]
        bits = 16
    else:
        raise ValueError(f"Unknown window format in {path}")
    if path.suffix.startswith(".bgr"):
        channels.reverse()
    if data == data[:stride] * (width * height):
        raise ValueError(f"Blank window in {path}")
    return width, height, bits, sha256(b"".join(channels)).digest()


def post_images(directory, images, passes):
    paths = sorted([*directory.glob("b*.post"), *directory.glob("b*-window-*")])
    if [p.stem.split("-")[:2] for p in paths] != [[f"b{i:03}", name] for i, name in enumerate(passes)]:
        raise ValueError(f"Missing or unexpected Bloom or window capture in {directory}")
    colour_stride = 8 if any(k.endswith(".half") for k in images) else 4
    windows = []
    for path in paths:
        if "-window-" in path.name:
            windows.append(window_pixels(path))
            continue
        width, height = map(int, path.stem.split("-")[-1].split("x"))
        stride = 1 if "-mask-" in path.name else colour_stride
        if width <= 0 or height <= 0 or path.stat().st_size != width * height * stride:
            raise ValueError(f"Incomplete pass in {path}")
        images[path.name] = sha256(path.read_bytes()).digest()
    return windows


def post_capture(directory, players, display):
    frames = samples(directory)
    images = stages(directory, players, post=True)
    size = (1280, 960) if display.get("anti_aliasing") == "ssaa2x" else (640, 480)
    if display.get("resolution_scaling") == "native":
        size = tuple(map(int, display["window_size"].split("x")))
    for tick in frames if "menus" in display else (60, 100, 140):
        images[f"frame {tick}"] = sha256(b"".join(rgb(frames[tick][1], size))).digest()
    passes = []
    if display.get("bloom", "off") != "off":
        if display.get("surface_bloom") == "true":
            passes.append("mask")
        passes.extend(("scene", "extract", "near", "wide"))
    images["window"], = post_images(directory, images, passes * players + ["window"])
    screenshot = (directory / "screenshot.png").read_bytes()
    if not screenshot.startswith(b"\x89PNG\r\n\x1a\n") or struct.unpack_from(">II", screenshot, 16) != size:
        raise ValueError(f"Invalid screenshot in {directory}")
    images["screenshot"] = sha256(screenshot).digest()
    aa = display.get("anti_aliasing", "off")
    expected = int(aa[4:-1]) if aa.startswith("msaa") else 0
    actual = re.findall(rb"capture MSAA samples (\d+)", (directory / "run.log").read_bytes())
    if actual != [str(expected).encode()]:
        raise ValueError(f"Expected {expected} MSAA samples, got {actual} in {directory}")
    images["visibility"] = visibility(directory)
    images["seeds"] = [item[0] for item in frames.values()]
    return images


def settings_frames(directory):
    changes = re.findall(rb"settings (\d+) tick (.+)", (directory / "run.log").read_bytes())
    expected = [
        "40 bloom default selected 1 mask 1 aa off samples 0 hdr 0",
        "60 bloom off selected 1 mask 0 aa off samples 0 hdr 0",
        "70 bloom stronger selected 1 mask 1 aa msaa2x samples 2 hdr 0",
        "80 bloom strong selected 1 mask 1 aa msaa4x samples 4 hdr 1",
        "100 bloom default selected 1 mask 1 aa off samples 0 hdr 0",
        "110 bloom default selected 1 mask 1 aa smaa samples 0 hdr 0",
        "120 bloom default selected 1 mask 1 aa fxaa samples 0 hdr 0",
        "140 bloom default selected 1 mask 1 aa off samples 0 hdr 0",
    ]
    if [row.decode().strip() for _, row in changes] != expected:
        raise RuntimeError(f"Unexpected settings in {directory}")
    return {row.decode().strip(): sha256(b"".join(rgb(directory / f"frame{int(frame):05}.bmp", (640, 480)))).digest()
            for frame, row in changes}


def check_map_visits(directory, vulkan):
    """Blood Gulch, pause-menu reset, menu, refused map, Blood Gulch, menu."""
    log = (directory / "run.log").read_bytes()
    first, reset, menu, refused, reload, leave, _ = re.split(rb"transition \d+ menu \d+", log)
    for section in (reset, menu, refused, leave):
        if any(marker in section for marker in (b"preparing map ", b"shader preparation:", b"reused the map list")):
            raise RuntimeError(f"Prepared shaders outside the gameplay map load in {directory}")
    if any(b"capture bar" in section for section in (reset, menu, leave)):
        raise RuntimeError(f"Restart or return to menu opened the loading screen in {directory}")
    for section in (first, reload):
        progress = [float(n) for n in re.findall(rb"capture bar (\d+\.\d+)", section)]
        if (not progress or progress[-1] != 1 or section.count(b"capture bar begin") != section.count(b"capture bar end")
                or section.count(b"capture bar begin") != 1 or progress != sorted(progress)):
            raise RuntimeError(f"Expected one continuous loading screen per visit in {directory}")
    if first.count(b"shader preparation: selected") != 1 or b"shader preparation: selected" in reload:
        raise RuntimeError(f"Expected the material scan on the first visit only in {directory}")
    hit = rb"reused the map list" if vulkan else rb"shader preparation: [1-9]\d* recipes"
    if not re.search(hit, reload):
        raise RuntimeError(f"Lost the shader list on returning from the menu in {directory}")


def check_cache(args, output):
    def run(name, saved, enabled=True, expected=0, reuse=False, samples_mode="off"):
        directory = output / name
        capture(args.vulkan, args.maps, directory, True, True, scene="bloodgulch", fire=True, lighting="hard",
                display=dict(bloom="default", surface_bloom="true", shader_cache=str(enabled).lower(),
                             anti_aliasing=samples_mode), save=saved)
        log = (directory / "run.log").read_bytes()
        loaded = re.findall(rb"opened pipeline cache with (\d+) bytes", log)
        if loaded != ([str(expected).encode()] if enabled else []):
            raise RuntimeError(f"Unexpected cache read in {directory}")
        prepared = re.findall(rb"selected (\d+) materials in (\d+) draw variants", log)
        restored = re.findall(rb"reused the map list \((\d+) pipelines, (\d+) cache-only hits\)", log)
        if reuse:
            if prepared or len(restored) != 1 or not int(restored[0][0]):
                raise RuntimeError(f"Expected one map list and no material scan in {directory}: {restored}, {prepared}")
        elif restored or len(prepared) != 1 or not all(map(int, prepared[0])):
            raise RuntimeError(f"Expected one automatic material pass in {directory}: {restored}, {prepared}")
        print(name, loaded, prepared, restored, flush=True)
        return [(seed, sha256(b"".join(rgb(path))).digest())
                for seed, path in samples(directory, loading=False).values()]

    with TemporaryDirectory() as tmp:
        saved = Path(tmp)
        reference = run("cold", saved)
        cache, = (saved / "shader_cache").glob("vulkan-*.bin")
        data = cache.read_bytes()
        # The application header precedes the driver's version-one header.
        if len(data) <= 48 or zlib.crc32(data[16:]) != struct.unpack_from("<I", data, 12)[0]:
            raise RuntimeError("No usable pipeline cache from the first launch")
        recipes, = cache.parent.glob("vulkan-*.recipes")
        if run("warm", saved, expected=len(data) - 16, reuse=True) != reference:
            raise RuntimeError("Loading cached pipelines changed the picture")
        written = cache.stat().st_mtime_ns
        records = {p: p.stat().st_mtime_ns for p in cache.parent.glob("vulkan-*.recipes")}
        if run("off", saved, enabled=False) != reference or cache.stat().st_mtime_ns != written:
            raise RuntimeError("Disabling the cache changed the picture or wrote the cache")
        for path, stamp in records.items():
            if path.stat().st_mtime_ns != stamp:
                raise RuntimeError("Disabling the cache rewrote the map list")
        run("msaa", saved, expected=cache.stat().st_size - 16, samples_mode="msaa2x")
        if len(list(cache.parent.glob("vulkan-*.recipes"))) != 2:
            raise RuntimeError("Different sample counts shared a map list")
        if run("return", saved, expected=cache.stat().st_size - 16, reuse=True) != reference:
            raise RuntimeError("Changing back to the original settings lost the map list")
        recipes.write_bytes(recipes.read_bytes()[:-1])
        if run("incomplete", saved, expected=cache.stat().st_size - 16) != reference:
            raise RuntimeError("An incomplete map recipe changed the picture")
        for name, offset in (("checksum", -1), ("uuid", 32), ("driver", 4), ("short", None)):
            invalid = bytearray(data)
            if offset is None:
                del invalid[48:]
            else:
                invalid[offset] ^= 128
            if name == "uuid":
                struct.pack_into("<I", invalid, 12, zlib.crc32(invalid[16:]))
            cache.write_bytes(invalid)
            if run(name, saved, reuse=True) != reference or cache.read_bytes() == invalid or list(cache.parent.glob("*.tmp")):
                raise RuntimeError(f"Cache recovery failed for {name}")


def check_post(args, output):
    def pair(scene, players=1, *, label=None, settings=None, effective=None, cycle=False, still=False, **display):
        label = label or "-".join([scene, str(players)] + [f"{k}={v}" for k, v in display.items()])
        runs = []
        for api, exe in (("gl", args.opengl), ("vk", args.vulkan)):
            directory = output / f"{label}-{api}"
            fire = bool(scene) and not still
            capture(exe, args.maps, directory, api == "vk", bool(scene), scene=scene, players=players,
                    fire=fire, lighting="hard" if fire else None, display=display, settings=settings, cycle=cycle)
            if "menu_open" in display and b"there is no widget named" in (directory / "run.log").read_bytes():
                raise RuntimeError(f"Failed to open menu in {directory}")
            images = post_capture(directory, players, effective or display)
            if still:
                frames = re.findall(rb"still (\d+) tick (\d+) seeds ([0-9a-f]+ [0-9a-f]+)",
                                    (directory / "run.log").read_bytes())
                if [int(t) for _, t, _ in frames] != [64, 92]:
                    raise RuntimeError(f"Missing weapon or radar frame in {directory}")
                for frame, tick, seeds in frames:
                    pixels = rgb(directory / f"frame{int(frame):05}.bmp")
                    images[f"still {int(tick)}"] = seeds, sha256(b"".join(pixels)).digest()
            if cycle:
                images.update(settings_frames(directory))
            runs.append(images)
        left, right = runs
        if left["seeds"] != right["seeds"]:
            raise RuntimeError(f"Simulation drift in {label}")
        if left != right:
            changed = [k for k in sorted(left.keys() | right.keys()) if left.get(k) != right.get(k)]
            raise RuntimeError(f"{label} differs in {changed}")
        print(label, "matched", left["window"][2], "bits per channel", flush=True)
        return left

    def compare_settings(left, right, setting, changes=True):
        if left["seeds"] != right["seeds"]:
            raise RuntimeError(f"Simulation drift across {setting} controls")
        if (left["frame 100"] != right["frame 100"]) != changes:
            raise RuntimeError(f"Unexpected image response to {setting}")

    if args.post == "menus":
        def menu(name, page="screen_effects", **options):
            display = dict(window_size="1280x960", resolution_scaling="native", menus="pc",
                           bloom="strong", surface_bloom="false", high_res_text="true")
            display.update(options)
            if display["menus"] == "pc":
                display["menu_open"] = ("main_menu/settings_select/player_setup/player_profile_edit/"
                                        f"video_settings/{page}/{page}_settings_screen")
            return pair(None, label=name, **display)

        base = menu("video")
        menu("hdr", "hdr", hdr="true")
        projections = [menu(f"decals-{mode}", "graphics", decal_projection=mode)
                       for mode in ("classic", "basic", "advanced")]
        if len({row["frame 100"] for row in projections}) != len(projections):
            raise RuntimeError("The Graphics menu did not show three distinct decal projection choices")
        compare_settings(base, menu("text", high_res_text="false"), "High resolution text")
        menu("classic", menus="xbox")
        menu("original", resolution_scaling="original")
        menu("colour", color_depth="10")
        menu("dither", dithering="true")
        menu("msaa", anti_aliasing="msaa2x", color_depth="10", dithering="true")
    elif args.post == "transitions":
        runs = []
        for api, exe in (("gl", args.opengl), ("vk", args.vulkan)):
            directory = output / api
            capture(exe, args.maps, directory, api == "vk", True, transitions=True, scene="b30",
                    settings=b'[display]\nbloom = "default"\nsurface_bloom = true\n',
                    display=dict(anti_aliasing="msaa2x"))
            visits = re.findall(rb"visit (\d+) frame (\d+) bloom (\w+) selected (\d) mask (\d)",
                                (directory / "run.log").read_bytes())
            states = [(step, bloom, selected, mask) for step, _, bloom, selected, mask in visits]
            if states != [(b"0", b"default", b"1", b"1"), (b"1", b"off", b"1", b"0"),
                          (b"4", b"default", b"1", b"1")]:
                raise RuntimeError(f"Unexpected Bloom state {states} in {directory}")
            images = stages(directory, 1, frames=len(visits), post=True)
            enabled = ["mask", "scene", "extract", "near", "wide", "window"]
            windows = post_images(directory, images, enabled + ["window"] + enabled)
            for (step, frame, *_), window in zip(visits, windows, strict=True):
                images[f"window {int(step)}"] = window
                images[f"visit {int(step)}"] = sha256(b"".join(rgb(directory / f"frame{int(frame):05}.bmp"))).digest()
            masks = sorted(directory.glob("*-mask-*.post"))
            if len(masks) != 2 or not any(masks[0].read_bytes()) or masks[0].read_bytes() == masks[1].read_bytes():
                raise RuntimeError(f"Missing or stale mask after a map change in {directory}")
            runs.append(images)
        left, right = runs
        if left != right:
            changed = [k for k in sorted(left.keys() | right.keys()) if left.get(k) != right.get(k)]
            raise RuntimeError(f"Map transitions differ in {changed}")
        print("Map transitions matched", len(left), "images")
    elif args.post == "settings":
        def saved(value):
            return f"[display]\nbloom = {value}\nsurface_bloom = true\n".encode()

        on = dict(bloom="default", surface_bloom="true")
        off = dict(bloom="off", surface_bloom="true")
        active = pair("b30", **on)
        disabled = pair("b30", **off)
        compare_settings(active, disabled, "Bloom")
        for value, expected, reference in (("true", on, active), ("false", off, disabled)):
            legacy = pair("b30", label=f"legacy-{value}", settings=saved(value), effective=expected)
            override = pair("b30", label=f"override-{value}", settings=saved("true" if value == "false" else "false"),
                            effective=expected, bloom=value)
            if legacy != reference or override != reference:
                raise RuntimeError(f"Incorrect boolean Bloom setting for {value}")
        changed = pair("b30", label="cycle", settings=saved('"default"'), effective=on, cycle=True)
        if changed["frame 60"] != disabled["frame 60"] or any(
                changed[k] != active[k] for k in active if k not in ("frame 60", "visibility")):
            raise RuntimeError("Bloom or AA state survived a settings change")
        for api in ("gl", "vk"):
            restored = (output / f"cycle-{api}" / "saved.toml").read_bytes()
            if pair("b30", label=f"restart-{api}", settings=restored, effective=on) != active:
                raise RuntimeError(f"Settings did not survive a restart after {api}")
    elif args.post == "filtering":
        pair("bloodgulch", label="weapon-and-radar", still=True)
        previous = pair("bloodgulch", anisotropic_filtering="0")
        for level in ("2", "4", "8", "16"):
            current = pair("bloodgulch", anisotropic_filtering=level)
            compare_settings(previous, current, f"{level}x anisotropic filtering")
            previous = current
        pair("b30", anisotropic_filtering="16", bloom="default", surface_bloom="true")
    elif args.post == "bloom":
        for hdr in ("false", "true"):
            strengths = [set(), set()]
            for bloom in ("off", "default", "strong", "stronger"):
                off, on = [pair("b30", hdr=hdr, bloom=bloom, surface_bloom=s) for s in ("false", "true")]
                compare_settings(off, on, f"Surface Bloom with Bloom {bloom} and HDR {hdr}", bloom != "off")
                for seen, run in zip(strengths, (off, on)):
                    seen.add(run["frame 100"])
            if any(len(seen) != 4 for seen in strengths):
                raise RuntimeError(f"Indistinguishable Bloom strengths with HDR {hdr}")
        # No sand is drawn here. Both settings must skip the mask and
        # leave every intermediate pass, screenshot and window unchanged.
        off, on = [pair("beavercreek", bloom="default", surface_bloom=s, effective=dict(bloom="default"))
                   for s in ("false", "true")]
        if off != on:
            raise RuntimeError("Surface Bloom changed an ineligible view")
    elif args.post == "colour":
        pair("b30", color_depth="10")
        pair("b30", dithering="true", bloom="default", surface_bloom="true")
        default = pair("b30", hdr="true", bloom="strong", surface_bloom="true")
        curves = set()
        for curve in ("neutral", "reinhard", "aces", "gt7"):
            selected = pair("b30", hdr="true", hdr_tone_mapping=curve, bloom="strong", surface_bloom="true")
            if curve == "neutral" and selected != default:
                raise RuntimeError("The default HDR curve differs from Neutral")
            curves.add(selected["frame 100"])
        if len(curves) != 4:
            raise RuntimeError("Two HDR curves produced the same image")
        low, high = [pair("b30", hdr="true", hdr_exposure=value, bloom="stronger") for value in ("0.25", "4.0")]
        compare_settings(low, high, "HDR exposure")
        pair("b30", hdr="true", hdr_output="true")
    else:
        for depth in ("true", "false"):
            off, on = [pair("bloodgulch", high_res_hud=hud, reversed_depth=depth, window_size="1280x960",
                            resolution_scaling="native", anti_aliasing="msaa2x") for hud in ("false", "true")]
            compare_settings(off, on, "High resolution HUD")
        base = pair("b30", anti_aliasing="off", bloom="default", surface_bloom="true")
        for aa in ("fxaa", "smaa", "ssaa2x", "msaa2x", "msaa4x", "msaa8x"):
            run = pair("b30", anti_aliasing=aa, bloom="default", surface_bloom="true")
            if base["seeds"] != run["seeds"] or base["window"] == run["window"]:
                raise RuntimeError(f"Invalid AA control or no visible change with {aa}")
        pair("bloodgulch", 2, anti_aliasing="smaa", bloom="default", surface_bloom="true")
        pair("bloodgulch", 2, anti_aliasing="msaa4x")
        # At this width an uneven two-sample resolve shows up every
        # fifth column. Check the full image, including partially covered edges.
        native = dict(anti_aliasing="msaa2x", window_size="2560x1440", resolution_scaling="native")
        pair("b30", label="msaa2x-native", **native)
        pair("b30", label="msaa2x-native-deep", color_depth="10", dithering="true",
             bloom="default", surface_bloom="true", **native)
        pair("b30", label="msaa2x-native-hdr", hdr="true", **native)
        pair("b30", anti_aliasing="msaa4x", reversed_depth="false")
        pair("b30", anti_aliasing="msaa4x", bloom="default", surface_bloom="true", hdr="true")
        pair("b30", anti_aliasing="msaa4x", bloom="default", surface_bloom="true", dithering="true")
        pair("b30", anti_aliasing="msaa2x", bloom="default", surface_bloom="true", dithering="true",
             color_depth="10")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--effects", action="store_true", help="Compare render passes, split screens and visibility")
    mode.add_argument("--lighting", action="store_true", help="Compare dynamic lighting and cached or redrawn Hard shadows")
    mode.add_argument("--soft", choices=("fast", "pcss"), help="Compare Soft shadows and verify the effective filter")
    mode.add_argument("--spots", choices=("hard", "fast", "pcss"), help="Compare fixtures and the flashlight")
    mode.add_argument("--sun", choices=("hard", "fast", "pcss"), help="Compare near and distant sun shadows")
    mode.add_argument("--scope", choices=("hard", "fast", "pcss"), help="Pan into and out of a scoped view")
    mode.add_argument("--cache", action="store_true", help="Check Vulkan pipeline cache reuse and recovery")
    mode.add_argument("--post", choices=("bloom", "colour", "aa", "filtering", "settings", "menus", "transitions"),
                      help="Compare post-processing and window pixels")
    mode.add_argument("--pacing", action="store_true", help="Time 300 uncapped Blood Gulch frame intervals")
    mode.add_argument("--long-pacing", action="store_true", help="Time 6,000 intervals on faster devices")
    mode.add_argument("--transitions", action="store_true", help="Restart, unload and recover from a refused map")
    for name in ("opengl", "vulkan", "maps", "output"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    if os.name == "nt" and any(p.name.lower() != "opence.exe" for p in (args.opengl, args.vulkan)):
        parser.error("Use OpenCE.exe for both builds so the driver profile applies.")
    output = args.output.resolve()
    output.mkdir()
    for name in ("ui.map", "bloodgulch.map"):
        print(name, sha256((args.maps / name).read_bytes()).hexdigest())
    if args.cache:
        return check_cache(args, output)
    if args.post == "menus":
        return check_post(args, output)
    if args.post:
        for name in ("b30.map", "beavercreek.map") if args.post == "bloom" else ("b30.map",):
            print(name, sha256((args.maps / name).read_bytes()).hexdigest())
        return check_post(args, output)
    if args.effects or args.lighting or args.soft or args.spots or args.sun or args.scope:
        return check_effects(args, output)
    if args.pacing or args.long_pacing:
        return check_pacing(args, output)
    if args.transitions:
        for api, exe in (("gl", args.opengl), ("vk", args.vulkan)):
            capture(exe, args.maps, output / api, api == "vk", True, transitions=True)
            check_map_visits(output / api, api == "vk")
            print(f"{api} restarted Blood Gulch, recovered from a refused map and returned to the menu")
        return
    different = False
    for level in ("menu", "bloodgulch"):
        runs = []
        for api, exe in (("gl", args.opengl), ("vk", args.vulkan)):
            for n in (1, 2):
                directory = output / f"{level}-{api}-{n}"
                capture(exe, args.maps, directory, api == "vk", level != "menu")
                runs.append(samples(directory))
        for tick in runs[0]:
            if len({run[tick][0] for run in runs}) != 1:
                print(f"Random streams differ at {level} tick {tick}. No cross-renderer result.")
                different = True
                continue
            gl, gl_control, vk, vk_control = [run[tick][1] for run in runs]
            if rgb(gl) != rgb(gl_control) or rgb(vk) != rgb(vk_control):
                print(f"{level} tick {tick} is not repeatable. No cross-renderer result.")
                different = True
                continue
            mean, worst, changed, above = compare(gl, vk)
            print(f"{level} tick {tick}  mean {mean:.5f}  max {worst}  pixels changed {changed}  above 4 {above}")
            different |= changed != 0
    if different:
        raise SystemExit("The captures differ. Inspect the images before sign-off.")


if __name__ == "__main__":
    main()
