"""Build a private, fixed-input copy of the configured desktop renderer for check_game.py."""

import argparse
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


def capture_source(scratch, source, *changes, prefix=""):
    """Fail if the capture point has moved."""
    source = Path(source)
    copy = scratch / source.name
    text = source.read_text(encoding="utf-8")
    for before, after, count in changes:
        if text.count(before) != count:
            raise ValueError(f"Check the capture point in {source}")
        text = text.replace(before, after)
    copy.write_text(prefix + text, encoding="utf-8")
    return copy


def instrument(graph, build, scratch, source, *changes, prefix=""):
    """Compile a copy with the original flags and includes."""
    source = Path(source)
    copy = capture_source(scratch, source, *changes, prefix=prefix)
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


PASSES = {
    "render_sky()": "sky",
    "render_objects()": "objects",
    "structure_render_lightmaps()": "lightmaps",
    "render_object_shadows()": "shadows",
    "structure_render_diffuse_texture()": "diffuse",
    "lights_render_specular()": "decals",
    "structure_render_reflection_mirrors()": "mirrors",
    "structure_render_reflections()": "reflections",
    "structure_render_fog()": "fog",
    "render_particles()": "particles",
    "rasterizer_transparent_geometry_draw(TRUE)": "water",
    "rasterizer_transparent_geometry_draw(FALSE)": "transparent",
    "structure_render_fog_screen()": "fogscreen",
    "rasterizer_lens_flares_draw()": "flares",
    "interface_draw_screen()": "interface",
    "rasterizer_screen_flash()": "flash",
}


def effects(graph, build, scratch, vulkan):
    hooks = []
    for call, label in PASSES.items():
        marker = f"\t\t{call};"
        capture = f'capture_effect("{label}", rasterizer_target, render.window_index);'
        # The primary and secondary decal layers end just before specular lighting.
        if label == "decals":
            hooks.append((marker, "\t\t" + capture + "\n" + marker, 1))
        else:
            hooks.append((marker, marker + "\n\t\t" + capture, 1))
    graph = instrument(graph, build, scratch, "source/render/render.c", *hooks,
                       prefix="extern void capture_effect(const char *, int, int);\n")
    # Supply a known flash at the window boundary without damaging a player.
    marker = "struct render_screen_flash *screen_flash)\n{"
    flash = """
    if (capture_fire() && game_time_initialized() && game_time_get() == 100)
    {
        screen_flash->type = _render_screen_flash_type_lighten;
        screen_flash->intensity = 0.25f;
        screen_flash->color.alpha = 1.f;
        screen_flash->color.red = 1.f;
        screen_flash->color.green = 0.5f;
        screen_flash->color.blue = 0.f;
        return;
    }"""
    graph = instrument(graph, build, scratch, "source/effects/player_effects.c", (marker, marker + flash, 1),
                       prefix="extern int capture_fire(void);\n")
    # Aim down and hold the trigger. Use the game's firing, impact and particle paths.
    marker = "player_control_action_test_check_reset_input_blob(input);"
    fire = """if (game_time_initialized() && capture_fire())
    {
        long tick = game_time_get();
        if (capture_scope())
        {
            if (tick == 35) SET_FLAG(input->player_control_flags, _player_control_rotate_weapons_bit, TRUE);
            if (tick == 70 || tick == 115) SET_FLAG(input->player_control_flags, _player_control_input_zoom_bit, TRUE);
        }
        if ((tick == 65 || tick == 125) && capture_flashlight())
            SET_FLAG(input->unit_control_flags, _unit_control_integrated_light_bit, TRUE);
        if (tick >= 60 && tick < 70) input->facing_delta.pitch = -0.08f;
        if (tick >= 80 && tick < 110)
        {
            input->primary_trigger = 1.f;
            SET_FLAG(input->unit_control_flags, _unit_control_weapon_primary_trigger_bit, TRUE);
        }
    }
    """
    # Put the camera beside a vehicle before the first capture. Keep its
    # original pose, attachments and materials throughout the burst.
    facing = "action.desired_facing = player->desired_angles;"
    actor = """if (game_time_initialized())
        {
            long tick = game_time_get();
            if (tick == 70 && capture_actor("camouflage"))
                cheat_active_camouflage_local_player(local_player_index);
            if (tick >= 55 && capture_actor("vehicle"))
            {
                if (tick == 55)
                {
                    struct object_iterator iterator;
                    struct object_datum *vehicle;
                    long index = player_get(local_player_get_player_index(local_player_index))->unit_index;
                    object_iterator_new(&iterator, _object_mask_vehicle, 0);
                    vehicle = object_iterator_next(&iterator);
                    if (index != NONE && vehicle)
                    {
                        real_point3d position = vehicle->object.position;
                        position.x -= 2.5f;
                        position.z += 0.3f;
                        object_set_position(index, &position, NULL, NULL);
                    }
                }
                player->desired_angles.yaw = 0;
                player->desired_angles.pitch = -0.2f;
                if (capture_scope())
                {
                    player->desired_angles.yaw = 0.01f * (tick - 60);
                    player->desired_angles.pitch = -0.05f;
                }
            }
        }
        """
    graph = instrument(graph, build, scratch, "source/game/player_control.c", (marker, fire + marker, 1),
                       (facing, actor + facing, 1),
                       prefix="extern int capture_fire(void);\nextern int capture_flashlight(void);\n"
                              "extern int capture_actor(const char *);\nextern int capture_scope(void);\n"
                              "extern void cheat_active_camouflage_local_player(short);\n")
    # Particle sprites are queued here and drawn later with the transparent geometry.
    graph = instrument(graph, build, scratch, "source/render/render_particles.c",
                       ("built_particle_count++;", "built_particle_count++; capture_particle_count++;", 1),
                       prefix="extern unsigned capture_particle_count;\n")
    # Occlusion fades use elapsed milliseconds. A slow screenshot must
    # not advance the fade between identical fixed-step lighting draws.
    graph = instrument(graph, build, scratch, "port/linux/game/plasma_occlusion.c",
                       ('#include "cseries.h"', '#include "cseries.h"\n#include "game/game.h"', 1),
                       ("unsigned long now = GetTickCount();",
                        "unsigned long now = (unsigned long)game_time_get() * 1000 / TICKS_PER_SECOND;", 1))
    # Invalidate only the local light's saved faces. Keep light selection, caster
    # culling and the first-person exclusions identical in the two runs.
    reset = """if (getenv("HALO_CAPTURE_REDRAW"))
    {
        map->tracked_faces = map->enclosure.count = map->view.valid = 0;
        map->clear_faces = map->view_clear_faces = 0;
    }"""
    order = "shadow_face_order(&order, bit, views, shared && !redraw, serial);"
    material = "draws[draw_count].camouflage = camouflage;"
    vehicle = "if (!object_model_caster(iterator.index"
    focus = "if (reach>radius) aim_distance = sun_scope_distance();"
    capture_source(scratch, "port/linux/game/modern_sun.inl",
                   (focus, focus + '\n    platform_log("sun focus %ld %.9g", game_time_get(), aim_distance);', 1))
    capture_source(scratch, "port/linux/src/modern_environment_gl.inl",
                   ("sun.valid &= reusable;", 'sun.valid &= getenv("HALO_CAPTURE_REDRAW") ? 0 : reusable;', 1),
                   ("sun.retained_tiles = sun_unchanged_object_tiles();",
                    'sun.retained_tiles = getenv("HALO_CAPTURE_REDRAW") ? 0 : sun_unchanged_object_tiles();', 1),
                   ("sun.writing = required & ~sun.valid;", 'sun.writing = required & ~sun.valid; '
                    'platform_log("sun tiles %d %d %d %d %d", soft, required, sun.writing, sky, sun.contact_side);', 1),
                   ("sun.retained_tiles = 0;", 'platform_log("sun pose %d %u %d", sun.ready, sun.retained_tiles, '
                    'sun.detail_drawn); sun.retained_tiles = 0;', 1),
                   ("sun.projecting = 0;\n    return ok;", 'platform_log("sun projection %d", ok); '
                    'sun.projecting = 0;\n    return ok;', 1))
    capture_source(scratch, "port/linux/src/modern_spots_gl.inl",
                   ("if (cacheable &&", 'if (!getenv("HALO_CAPTURE_REDRAW") && cacheable &&', 1),
                   ("spots.layer=layer;", 'spots.layer=layer; platform_log("spot layer %d", layer);', 1),
                   ("spots.soft=soft;", 'spots.soft=soft; platform_log("spot source %d %d %.9g %.9g %.9g", '
                    'soft, slot, origin[0], origin[1], origin[2]);', 1))
    graph = instrument(graph, build, scratch, "port/linux/game/modern_shadows.c",
                       (vehicle, 'if (TEST_FLAG(_object_mask_vehicle, object->object.type)) '
                        'platform_log("vehicle caster");\n        ' + vehicle, 1))
    graph = instrument(graph, build, scratch, "port/linux/src/modern_shadows_gl.c",
                       ("soft_filter = soft;", 'soft_filter = soft;\n    platform_log("cube light %d %d %.9g %.9g %.9g %.9g", '
                        'soft, slot, position[0], position[1], position[2], radius);', 1),
                       (material, 'if (alpha && !opaque) platform_log("cutout caster");\n    ' + material, 1),
                       ("map->valid = 0;", "map->valid = 0;\n    " + reset, 1),
                       ("int redraw_faces = 0;", "int redraw_faces = 0, world_faces = 0;", 1),
                       (order, order + "\n                if (!pass) world_faces++;", 1),
                       ("return map->valid;", 'platform_log("local cube %d %d %d %d", map->valid, draw_count, '
                        'world_faces, map->view_map);\n    return map->valid;', 1),
                       prefix="#include <stdlib.h>\n")
    if vulkan:
        source = Path(__file__).with_name("capture_effects_vk.inl").read_text(encoding="utf-8")
        present = "void vulkan_present(void)"
        graph = instrument(graph, build, scratch, "port/linux/vulkan/vulkan.c",
                           (present, source + "\n" + present, 1),
                           ("if (present_thread && !vsync", "if (!snapshot_count && present_thread && !vsync", 1),
                           ("if (statistics && ++presents", "save_snapshots();\n\tif (statistics && ++presents", 1))
    return graph


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--effects", action="store_true", help="Capture each view at tick 100 and log visibility tests")
    args = parser.parse_args()
    graph = Path("build.ninja").read_text(encoding="utf-8")
    windows = os.name == "nt"
    platform = "windows" if windows else "linux"
    build = Path("build") / platform
    vulkan = f"rule {platform}_vulkan_shader" in graph
    suffix = "-effects" if args.effects else "-capture"
    output = Path("build/vulkan") / (platform + ("-vk" if vulkan else "-gl") + suffix)
    output.mkdir(parents=True, exist_ok=True)
    exe = "OpenCE.exe" if windows else "opence"
    shaders = ["draw.vert.spv", "draw.frag.spv", "draw.depth.frag.spv", "shadow.vert.spv",
               "shadow.frag.spv", "shadow.sky.frag.spv", "projector.vert.spv", "projector.frag.spv"] if vulkan else []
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
        hook = 'if (screenshot_every < 0)\n\t\tscreenshot_every = config_integer("debug.screenshot_every");'
        capture = CAPTURE
        changes = []
        if args.effects:
            graph = effects(graph, build, scratch, vulkan)
            source = Path(__file__).with_name("capture_effects.inl").read_text(encoding="utf-8")
            write = "static void write_screenshot(struct render_target_entry *target)"
            changes.append((write, source + "\n" + write, 1))
            capture = capture.replace("screenshot_every = 0;", "capture_visibility(tick);\n        screenshot_every = 0;")
        graph = instrument(graph, build, scratch, "port/linux/src/d3d8_gl.c", *changes, (hook, capture, 1))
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
