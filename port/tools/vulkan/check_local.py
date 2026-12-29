"""Compare present_test --soft against individual rays through a half-covered +Z face."""

from array import array
from math import floor, sqrt
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from check_game import rgb


CASES = ((64, 2, 0), (68, 2, 0), (64, 2, .25), (64, 1, 0), (0, 2, 0))
DISK = [(0, 0), (.35, .35), (-.35, -.35), (.35, -.35), (-.35, .35),
        (.85, .18), (-.85, -.18), (-.18, .85), (.18, -.85),
        (.51, .72), (-.51, -.72), (-.72, .51), (.72, -.51)]


def visibility(x, y, edge, height, slope, mode):
    # The 64 by 64 receiver spans the middle of a 128 by 128 face.
    # The blocker lies on Z = 1 and the receiver on Z = height + X * slope.
    z = height + slope * x
    u, v = 64 * (1 + x / z), 64 * (1 + y / z)
    distance = sqrt(x*x + y*y + z*z)
    disk = [(a * 1.45, b * 1.45) for a, b in DISK[:5]] if mode == 1 else DISK
    limit = 4 if mode == 1 else 8

    def blocker(i, j):
        if i >= edge:
            return 0
        a, b = (i - 63.5) / 64, (j - 63.5) / 64
        length = sqrt(1 + a*a + b*b)
        receiver = length * height / (1 - slope * a)
        return length if length < receiver - .0005 else 0

    radius = 0
    if mode:
        hits = [blocker(floor(u + limit*a), floor(v + limit*b)) for a, b in disk]
        if any(hits):
            mean = sum(hits) / sum(hit > 0 for hit in hits)
            radius = min(limit, max(0, 64 / z * .04 * (distance - mean) / mean))
    taps = disk if radius else [(0, 0)]
    lit = 0
    for a, b in taps:
        px, py = u + radius*a - .5, v + radius*b - .5
        for i in (floor(px), floor(px) + 1):
            for j in (floor(py), floor(py) + 1):
                if not blocker(i, j):
                    lit += (1 - abs(px - i)) * (1 - abs(py - j))
    return lit / len(taps)


def check(executable):
    directory = executable.parent
    with TemporaryDirectory() as tmp:
        path = Path(tmp) / "reference.bin"
        values = array("f", (visibility((x - 31.5) / 32, (31.5 - y) / 32, *case, mode)
                             for case in CASES for mode in range(3) for y in range(64) for x in range(64)))
        path.write_bytes(values.tobytes())
        subprocess.run([executable, "--soft", path], cwd=directory, check=True)
    for case in range(len(CASES)):
        outputs = []
        for mode in range(3):
            path = directory / f"local-{case}-{mode}.bmp"
            red, green, blue = rgb(path, (64, 64), minimum_colours=1)
            expected, g, b = rgb(directory / f"reference-{case}-{mode}.bmp", (64, 64), minimum_colours=1)
            if not red == green == blue or not expected == g == b:
                raise ValueError(f"Unexpected colour in {path}")
            for index, (pixel, value) in enumerate(zip(red, expected)):
                if pixel != value:
                    x, y = index % 64, index // 64
                    raise ValueError(f"{path} at {x},{y} expected {value}, got {pixel}")
            outputs.append(red)
        if len(set(outputs)) != (3 if case < 3 else 1):
            raise ValueError(f"Unexpected filter response in case {case}")
        print(f"Case {case} matched Hard, Fast and PCSS")


if __name__ == "__main__":
    check(Path(sys.argv[1]).resolve())
