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
from tempfile import TemporaryDirectory


def loading_pattern():
    """A 24-bit TGA with edges and gradients so missing feedback cannot hide in black."""
    header = struct.pack("<BBB9xHHBB", 0, 0, 2, 320, 240, 24, 0)
    return header + bytes(c for y in range(240) for x in range(320)
                          for c in (x % 256, y, 255 if (x // 32 + y // 24) % 2 else 0))


def capture(exe, maps, output, vulkan, level, pacing=False, long_pacing=False, transitions=False,
            scene=None, players=1, fire=False, lighting=None, redraw=False, soft=None, fixtures=False, flashlight=False,
            sun=False, distant=False, tint=True, detail=12, cheaper=False, scope=False):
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
            for name in ("draw.vert.spv", "draw.frag.spv", "draw.depth.frag.spv", "shadow.vert.spv",
                         "shadow.frag.spv", "shadow.sky.frag.spv", "projector.vert.spv", "projector.frag.spv"):
                shutil.copy2(exe.parent / name, root / name)
        for name in ("ui.map", (scene or "bloodgulch") + ".map"):
            shutil.copy2(maps / name, root / "maps" / name)
        (root / "maps" / "loading.tga").write_bytes(loading_pattern())
        if level:
            name = scene or "bloodgulch"
            folder = "" if name in ("a30", "b30", "c40") else "test\\"
            split = f"player_spawn_count {players}\n" if players > 1 else ""
            (root / "init.txt").write_text(f"{split}map_name levels\\{folder}{name}\\{name}\n")
        env = {k: v for k, v in os.environ.items() if not k.startswith("HALO_")}
        env.update(HALO_DATA_ROOT=tmp, HALO_SAVE_ROOT=tmp, HALO_LOG_ROOT=tmp,
                   HALO_NET_ONLINE="false", HALO_NET_JOIN_FROM_CLIPBOARD="false",
                   HALO_NET_ALLOW_UPNP="false", HALO_COMMUNITY_MAPS_ONLINE="false",
                   HALO_NET_PUBLIC_LOBBY="false", HALO_NET_ADDRESS="127.0.0.1",
                   HALO_NET_BROADCAST="127.0.0.2", HALO_UPDATE_AUTO="false", HALO_DISCORD_APPLICATION="",
                   HALO_HIDDEN_WINDOW="1", HALO_DISPLAY_MODE="windowed", HALO_WINDOW_SIZE="640x480",
                   HALO_FIXED_STEP="1", HALO_NO_VSYNC="1", HALO_MAX_FPS="30", HALO_EXIT_AFTER="45",
                   HALO_GPU_STATS="1",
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
        with (output / "run.log").open("wb") as log_file:
            result = subprocess.run([game], cwd=root, env=env, stdout=log_file,
                                    stderr=subprocess.STDOUT, timeout=100,
                                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        log = (output / "run.log").read_bytes()
        if (root / "debug.txt").exists():
            shutil.copy2(root / "debug.txt", output)
        result.check_returncode()
        if any(s in log for s in (b"VUID-", b"SYNC-HAZARD", b"Validation Error", b"crash:")):
            raise RuntimeError(f"Renderer error. See {output / 'run.log'}")
        if (b"Vulkan:" if vulkan else b"OpenGL 4.") not in log:
            raise RuntimeError(f"Unexpected renderer. See {output / 'run.log'}")
        if (os.name == "nt" and not vulkan and re.search(rb"OpenGL 4\.[^\n]*NVIDIA", log)
                and b"On at driver startup" not in log):
            raise RuntimeError(f"NVIDIA driver threading was not enabled. See {output / 'run.log'}")
        if transitions:
            menus = re.findall(rb"transition \d+ menu (\d+)", log)
            debug = (output / "debug.txt").read_bytes()
            if menus != b"0 0 1 1 0 1".split() or b"custom edition: refused 'custom_maps\\missing'" not in debug:
                raise RuntimeError(f"Failed map transition. See {output}")


def samples(directory):
    records = {}
    log = (directory / "run.log").read_bytes()
    for frame, tick, seeds, feedback in re.findall(
            rb"capture (\d+) tick (-?\d+) seeds ([0-9a-f]+ [0-9a-f]+) feedback ([01])", log):
        tick = int(tick)
        if tick in records or (tick < 0) != (feedback == b"1"):
            raise RuntimeError(f"Unexpected capture at tick {tick} in {directory}")
        records[tick] = seeds, directory / f"frame{int(frame):05}.bmp"
    if list(records) != [-1, -2, 60, 100, 140]:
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


def stages(directory, players, frames=1):
    from build_capture import PASSES

    images = {}
    views = defaultdict(list)
    for path in sorted(directory.glob("*.rgba")):
        number, target, window, stage, size = path.stem.split("-")
        width, height = map(int, size.split("x"))
        if number != f"p{len(images):03}" or path.stat().st_size != width * height * 4:
            raise RuntimeError(f"Missing or incomplete capture at {path}")
        images[path.name] = sha256(path.read_bytes()).digest()
        views[int(target), int(window)].append(stage)
    if (any(labels != list(PASSES.values()) * frames for labels in views.values()) or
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--effects", action="store_true", help="Compare render passes, split screens and visibility")
    mode.add_argument("--lighting", action="store_true", help="Compare dynamic lighting and cached or redrawn Hard shadows")
    mode.add_argument("--soft", choices=("fast", "pcss"), help="Compare Soft shadows and verify the effective filter")
    mode.add_argument("--spots", choices=("hard", "fast", "pcss"), help="Compare fixtures and the flashlight")
    mode.add_argument("--sun", choices=("hard", "fast", "pcss"), help="Compare near and distant sun shadows")
    mode.add_argument("--scope", choices=("hard", "fast", "pcss"), help="Pan into and out of a scoped view")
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
    if args.effects or args.lighting or args.soft or args.spots or args.sun or args.scope:
        return check_effects(args, output)
    if args.pacing or args.long_pacing:
        return check_pacing(args, output)
    if args.transitions:
        for api, exe in (("gl", args.opengl), ("vk", args.vulkan)):
            capture(exe, args.maps, output / api, api == "vk", True, transitions=True)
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
