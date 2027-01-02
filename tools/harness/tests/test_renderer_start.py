"""Only a completed device check can select OpenGL without asking the player."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure  # noqa: E402


def renderer(control=None):
    platform = read("port/linux/src/sdl_platform.c")
    types = enum_with(read("port/linux/src/sdl_platform.h"), "_platform_renderer_failed")
    types += "\n" + structure(read("port/linux/vulkan/vulkan_game.h"), "vulkan_error")
    code = "\n".join(function(platform, name) for name in
                     ("vulkan_log_message", "vulkan_fatal_error", "platform_start_renderer",
                      "platform_renderer_save", "renderer_restart_offer"))
    if control:
        code = mutated(code, *control)
    return build("renderer_start", (("types.inc", types), ("under_test.inc", code)))


@pytest.mark.parametrize("case", [
    "auto", "vulkan", "opengl", "unsupported", "already-shown", "forced-unsupported",
    "once", "always", "cancel", "closed", "hidden", "override", "read-only", "opengl-failed",
    "fatal", "hidden-fatal", "unwritable", "buffers-failed",
    "save-auto", "save-opengl", "save-vulkan", "save-later", "save-override", "save-read-only",
    "save-unchanged", "save-unsupported", "save-running",
])
def test_renderer_start(case):
    status, output = run(renderer(), case)
    assert status == 0, output


@pytest.mark.parametrize("case,before,after", [
    ("once", "automatic && error.unsupported", "automatic"),
    ("forced-unsupported", "automatic && error.unsupported", "automatic || error.unsupported"),
    ("always", "answer == 1 &&", "answer == 0 &&"),
    ("already-shown", '!config_boolean("display.vulkan_notice_shown")', "TRUE"),
    ("save-later", "choices, 2, 1) == 0", "choices, 2, 1) == 1"),
])
def test_negative_control(case, before, after):
    status, output = run(renderer((before, after)), case)
    assert status == CHECK_FAILED, output


@pytest.mark.parametrize("prefix", ["halo-linux: ", ""])
def test_windows_log(tmp_path, prefix):
    code = function(read("port/windows/src/win32_posix.c"), "open_game_log")
    exe = build("windows_log", (("log.inc", code),))
    log = tmp_path / "halo.log"
    report = "Vulkan startup failure: missing shaders.\nGPU details"
    end = "\nEnd of Vulkan report.\n"
    log.write_text(prefix + "Vulkan fatal error: earlier session." + end + prefix + report + end)
    assert run(exe, log.name, cwd=tmp_path)[0] == 0
    assert log.read_text() == f"Previous launch:\n{report}\nCurrent launch:\ngame started\n"
    assert run(exe, log.name, cwd=tmp_path)[0] == 0
    assert log.read_text() == "game started\n"
    log.unlink()
    log.mkdir()
    assert run(exe, log.name, cwd=tmp_path)[0] == 0
    assert log.is_dir()
