"""Build a private, fixed-input copy of the configured desktop renderer for check_game.py."""

import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory


# The loader may present any number of frames before tick zero. Record the
# actual submission number and both random streams alongside each picture.
CAPTURE = """{
        extern long game_time_get(void);
        extern unsigned char game_time_initialized(void);
        extern unsigned long get_random_seed(void);
        extern unsigned long *get_global_local_random_seed_address(void);
        extern void platform_request_quit(void);
        static int loading;
        long tick = game_time_initialized() ? game_time_get() : -1;
        int feedback = device.front_buffer_taken == device.frame + 1;

        screenshot_every = 0;
        if (!config_integer("debug.screenshot_every"))
        {
            /* Time whole frames without readback. Log only after the last sample. */
            static struct timespec times[6001];
            static int samples, intervals;

            if (!intervals) intervals = getenv("HALO_CAPTURE_LONG_PACING") ? 6000 : 300;
            if (tick >= 60 && samples <= intervals)
            {
                clock_gettime(CLOCK_MONOTONIC, &times[samples++]);
                if (samples > intervals)
                {
                    int i;

                    for (i = 1; i < samples; i++)
                        platform_log("frame interval %lu ns", (unsigned long)(
                            (times[i].tv_sec - times[i - 1].tv_sec) * 1000000000ll +
                            times[i].tv_nsec - times[i - 1].tv_nsec));
                    platform_request_quit();
                }
            }
        }
        else if (getenv("HALO_CAPTURE_TRANSITIONS"))
        {
            extern unsigned char game_time_menu_scene(void);
            extern void main_set_map_name(const char *);
            extern void main_reset_map(void);
            extern void main_goto_main_menu(void);
            static long previous = -1;
            static int step;

            /* Wait for the new scene's clock. A fade can leave the
            old scene drawing for several more ticks. */
            if (tick == 60 && previous != tick && !feedback)
            {
                platform_log("transition %d menu %d", step, game_time_menu_scene());
                switch (step++)
                {
                case 0: main_reset_map(); break;
                case 1: main_goto_main_menu(); break;
                case 2: main_set_map_name("custom_maps\\\\missing"); break;
                case 3: main_set_map_name("levels\\\\test\\\\bloodgulch\\\\bloodgulch"); break;
                case 4: main_goto_main_menu(); break;
                case 5: platform_request_quit(); break;
                }
            }
            if (!feedback) previous = tick;
        }
        else
        {
            if (tick == 60 || tick == 100 || tick == 140 || (tick < 0 && feedback && ++loading <= 2))
            {
                platform_log("capture %lu tick %ld seeds %08lx %08lx feedback %d", device.frame,
                    tick < 0 ? -loading : tick, get_random_seed(), *get_global_local_random_seed_address(), feedback);
                screenshot_every = 1;
            }
            if (tick >= 140) platform_request_quit();
        }
    }"""


def instrument(graph, build, scratch, source, *changes, prefix=""):
    """Compile a copy with the original flags and includes. Fail if the source has moved."""
    source = Path(source)
    copy = scratch / source.name
    text = source.read_text(encoding="utf-8")
    for before, after, count in changes:
        if text.count(before) != count:
            raise ValueError(f"Check the capture point in {source}")
        text = text.replace(before, after)
    copy.write_text(prefix + text, encoding="utf-8")
    obj = build / "obj" / source.with_suffix(".o")
    replacement = copy.with_suffix(".o")
    graph = graph.replace(str(obj), str(replacement))
    start = graph.index(f"build {replacement}:")
    flags = graph.index("  cflags =", start) + len("  cflags =")
    rule = graph[start:flags]
    if f"{source} |" not in rule:
        raise ValueError(f"Missing compiler input for {source}")
    return (graph[:start] + rule.replace(str(source), str(copy)) +
            " -I" + source.parent.as_posix() + graph[flags:])


def main():
    graph = Path("build.ninja").read_text(encoding="utf-8")
    windows = os.name == "nt"
    platform = "windows" if windows else "linux"
    build = Path("build") / platform
    vulkan = f"rule {platform}_vulkan_shader" in graph
    output = Path("build/vulkan") / (platform + ("-vk" if vulkan else "-gl") + "-capture")
    output.mkdir(parents=True, exist_ok=True)
    exe = "OpenCE.exe" if windows else "opence"
    shaders = ["draw.vert.spv", "draw.frag.spv", "draw.depth.frag.spv"] if vulkan else []
    with TemporaryDirectory(dir=output) as tmp:
        scratch = Path(tmp).resolve().relative_to(Path.cwd())
        graph = instrument(graph, build, scratch, "source/math/random_math.c",
                           ("return system_seconds()^system_milliseconds()^rand();", "return 12345;", 1),
                           prefix="unsigned long *capture_sound_seed(void) { static unsigned long seed = 12345; return &seed; }\n")
        # Audio permutations follow playback time even with a dummy device.
        # Keep their random draws out of the visual stream in the test only.
        for source in ("source/sound/sound_definitions.c", "source/sound/sound_manager.c"):
            graph = instrument(graph, build, scratch, source,
                               prefix="#define get_global_local_random_seed_address capture_sound_seed\n")
        # A slower load can consume more local random numbers before the first tick.
        seed = "set_random_seed(game_globals->options.random_seed);"
        graph = instrument(graph, build, scratch, "source/game/game.c",
                           (seed, seed + "\n\t*get_global_local_random_seed_address() = 12345;", 1))
        # Pin the focus plasma and flash phases. Leave widget timeouts and input alone.
        graph = instrument(graph, build, scratch, "source/interface/ui_widget.c",
                           ("long time = system_milliseconds();", "long time = 10000;", 1),
                           ("widget_globals.current_system_milliseconds *", "10000UL *", 3))
        graph = instrument(graph, build, scratch, "source/interface/progress_bar.c",
                           ("last_t= progress;", "progress= 0.5f;\n\tlast_t= progress;", 1),
                           ("current_time= GetTickCount();", "current_time= 10000;", 1))
        graph = instrument(graph, build, scratch, "port/linux/src/d3d8_gl.c",
                           ('if (screenshot_every < 0)\n\t\tscreenshot_every = config_integer("debug.screenshot_every");',
                            CAPTURE, 1))
        graph = graph.replace(str(build / exe), str(output / exe))
        ninja = scratch / "capture.ninja"
        ninja.write_text(graph, encoding="utf-8")
        subprocess.run(["ninja", "-f", ninja, output / exe, *(build / name for name in shaders)], check=True)
    for name in [*shaders, "SDL3.dll", "libSDL3.so.0", "talking-timer.bin"]:
        if (build / name).is_file():
            shutil.copy2(build / name, output / name)
    print(output / exe)


if __name__ == "__main__":
    main()
