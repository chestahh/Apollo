"""Replay the desktop geometry cache across fenced frames without a GPU."""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import build, function, read, run, structure  # noqa: E402


def test_geometry_reuse():
    source = read("port/linux/vulkan/vulkan.c")
    code = [line for line in source.splitlines() if line.startswith("#define GEOMETRY_")]
    code += [structure(source, name) for name in ("geometry_range", "geometry_cache")]
    code += [function(source, "begin_geometry")]
    parts = (("cache.inc", "\n".join(code)), ("stream.inc", function(source, "vulkan_stream")))
    status, output = run(build("vulkan_geometry", parts), "reuse")
    assert status == 0, output
