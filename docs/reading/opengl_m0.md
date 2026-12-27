# M0 Windows OpenGL performance targets

The twelve Windows targets are frozen at Apollo
`398e96e0e46cfb1467c323deaed06cbc58d42ca7`. Use the
[full-precision results](opengl_m0_windows.csv) with the
[comparison protocol](renderer_validation.md). Compare Vulkan against
`target_fps` for each route and shadow mode at matching quality. The
three run columns preserve the inputs to each mean. The table below
rounds the results for display.

Record later OpenGL measurements separately so that changes in shared
code, drivers or hardware cannot silently move these targets. Keep the
low and hitch measurements alongside the mean. Measure other hardware
and platforms independently.

## Results

Each target averages three real-time runs of 180 seconds. The first minute
starts at the same marker as the full run. The worst minute is the mean
of the three runs' slowest rolling minutes. Time below 240 sums the full
duration of intervals over 4.167 ms using the unrounded threshold.
The longest streak is the largest across all three runs.

| Route | Shadows | Target FPS | Run range | First 60 s FPS | Worst 60 s FPS | 1% low FPS | Time below 240 | Longest streak |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Tropical Standard | Hard | 334.8 | 326.9–342.5 | 338.1 | 326.4 | 234.6 | 0.8% | 24.0 ms |
| Tropical Standard | Soft Fast | 309.8 | 307.1–313.5 | 315.9 | 299.0 | 211.8 | 2.5% | 90.6 ms |
| Tropical Standard | Soft PCSS | 279.0 | 271.7–284.5 | 276.3 | 272.3 | 163.9 | 12.0% | 1296.9 ms |
| Tropical East | Hard | 282.3 | 278.5–284.6 | 282.7 | 276.3 | 183.3 | 4.8% | 6555.5 ms |
| Tropical East | Soft Fast | 263.6 | 251.6–270.7 | 262.6 | 257.6 | 181.7 | 16.2% | 206.2 ms |
| Tropical East | Soft PCSS | 228.8 | 224.6–231.6 | 229.1 | 224.0 | 169.5 | 71.1% | 4865.6 ms |
| Two Betrayals fixed | Hard | 256.3 | 252.8–260.8 | 259.1 | 247.7 | 161.7 | 31.6% | 485.5 ms |
| Two Betrayals fixed | Soft Fast | 241.7 | 241.0–243.2 | 241.5 | 234.3 | 153.5 | 48.0% | 630.0 ms |
| Two Betrayals fixed | Soft PCSS | 204.0 | 194.4–222.6 | 206.7 | 198.0 | 145.2 | 89.9% | 8503.9 ms |
| Two Betrayals moving | Hard | 271.5 | 261.3–282.9 | 269.5 | 263.6 | 179.5 | 20.1% | 381.4 ms |
| Two Betrayals moving | Soft Fast | 239.6 | 230.2–255.7 | 242.7 | 232.5 | 144.2 | 51.3% | 1718.1 ms |
| Two Betrayals moving | Soft PCSS | 225.7 | 206.2–239.9 | 221.5 | 217.6 | 147.6 | 68.1% | 3800.0 ms |

No row establishes an uninterrupted 240 FPS minimum. Treat 240 as a
diagnostic threshold. Never pool a quiet scene with combat to meet a target.

## Reference workload

- Apollo `398e96e0e` on Windows 11 Pro build 26300. Portable x86 release,
  Clang 23.1.4, project PGO and LTO. Core i7-14700K, RTX 5070 Ti, NVIDIA
  621.47, OpenGL 4.5, Balanced power scheme.
- Direct `OpenCE.exe` launch for every pass. Verified NVIDIA threaded
  optimisation On before GL initialisation and at driver startup. Checked
  temporary profile cleanup. Hidden SDL window with hardware rendering
  and dummy audio. V-sync off, max FPS −1, three frames in flight.
- 2560 × 1440, 2× MSAA, 16× anisotropy, reversed depth, 10-bit SDR window,
  dithering, Surface Bloom, highest model detail, culling 31, draw distance
  4096, FOV 100, viewmodel FOV 95, interpolation on. Dynamic world,
  vehicle, muzzle, projectile, shield, ammunition and per-pixel lighting on.
  2048 shadow maps, fixtures, flashlight shadows, sun and distant sun on,
  detail range 20, default near filter. Extra flashlight slot, emissive
  shader shadows and sun colour tint off.
- Reconstructed the routes from the local maps. Historical camera scripts
  and saves were unavailable. The measurements establish a new reference.
  Alternate the filter order by starting with Hard, then Fast, then PCSS
  across the three rounds. Use a new process and a copy of that route and
  mode's warmed shader cache for each timed pass.
- **Bigass Tropical** used the direct solo load of Workshop 3010816711's
  `tropical_mcc` and its matching resources. Standard follows the sand
  track between approximately X 30 and 52 with turns and pitch changes.
  East walks the heavier western stretch from about X 31 to 37 facing
  world +X. There are no bots on either route.
- **Two Betrayals** used Xbox `c40`. The test activated the door switches
  through the game console, crossed the encounter triggers and staged
  the player at the control-room exit before timing. The game ran its
  own AI and effects with the deathless-player and bottomless-clip
  flags for sustained plasma fire. Fixed held the camera at approximately
  (337.6, −655.3, 74.4463), yaw 202°, pitch 0°. Moving strafed while
  sweeping yaw ±13° and pitch ±2.5°. Check the repeat ranges and sampled
  lights and projectiles because the firefight can develop differently.

## What the results can establish

The offline test build added scripted inputs and a timing probe in
disposable copies of player control and stats logging. The renderer was
unchanged. The timestamps use Apollo's monotonic microsecond clock at the
interface statistics call. Count consecutive intervals from game tick 450
through the first complete interval reaching 180 seconds. This measures
application throughput. It does not measure physical presentation, input
latency or the cost of individual GPU passes. Probe overhead was not
independently calibrated.

All 1,694,021 intervals are included. Standard PCSS repeat 3 had
1,010.689 ms and 835.526 ms intervals in its first four seconds.
East Hard repeat 2 reached 160.335 ms early in the run. The two
180-second windows covered 54 and 6 fewer simulation ticks than the
usual 5,400. The timestamps alone cannot explain the pauses. Keep them
visible in the reference and compare the slow frames separately.

The private evidence bundle contains the raw frame intervals, run and
capture manifests, replay inputs, local data checksums, observer samples,
graphics diagnostics, GPU samples and 24 PNGs. Capture passes used empty
application shader caches and logged batches of 60 presents separately
from timing. One moving Hard startup batch skipped a draw without a
program. Loading also logged an unavailable vertex shader permutation
and campaign startup logged a director index assertion. These observations
need separate investigation before visual parity sign-off.

The next comparisons still need a matching baseline on each other
platform, actual presentation measurements and per-pass draw traces
to locate the first divergence. No Vulkan or Radeon results are inferred.
