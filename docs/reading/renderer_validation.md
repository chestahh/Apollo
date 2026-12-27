# How to compare the renderers

Use this protocol with the [OpenGL audit](opengl_renderer.md) and the
[migration plan](vulkan_renderer.md). The reference is Apollo `testing` at
`398e96e0e`. Before measuring a new branch, also build the matching base
revision with the same compiler, optimization flags, profile, dependencies
and instrumentation. Distinguish regressions in shared code from a backend
difference. Use the [frozen Windows M0 targets](opengl_m0.md) for the
reference hardware. Report paired measurements on the current branch
alongside those targets.

## Evidence available at the audit

- [stats_log.c](../../port/linux/game/stats_log.c) reports roughly one
  second of frame rate, mode, map, driver and view size. Use
  `HALO_STATS_LOG=1` to check the workload.
- [GPU statistics](../../port/linux/src/d3d8_gl.c#L10229) report every
  **60 frames**, including draw and upload activity, target changes,
  skipped work and a maximum interval in whole milliseconds. Use
  `HALO_GPU_STATS=1` to establish draw and upload parity.
- [Trace controls](../../port/linux/src/port_config.c#L1564) include
  `debug.gpu_trace_frame`, constant tracing, shader dumps and texture
  diagnostics. A dump or screenshot can change timing. Capture correctness
  and speed separately.
- None of these summaries measures per-pass GPU duration, 0.1% lows or
  consecutive frames over 4.167 ms. Never interpolate missing samples.
  Keep aggregate-only runs labelled as such.

## Establish the reference

1. Record commit, clean status, compiler and build flags, OS, power policy,
   CPU, active GPU, driver, API, memory, output refresh and present mode.
   Record requested **and effective** renderer, view size, window size, render
   scale, V-sync, cap, queue depth, interpolation, FOV, detail, draw distance,
   culling, filtering, colour path, AA, shader preparation, texture budgets,
   emitters, shadow mode, filter, resolution, sun and fixture options.
2. Record local map and resource checksums, game type, checkpoint, bots,
   player count, splits, route, input sequence, camera, event markers and
   starting conditions. Keep user data, paths, screenshots and cache contents
   private. Preserve originals. Use a disposable save/cache root per run.
3. Use the release executable with graphics active. For automated windowed
   runs use an isolated display and verify hardware acceleration and focus.
   A hidden or virtual display may throttle, change adapters or omit
   presentation. Label those runs and confirm real presentation separately.
   Use the same display path for both builds. A null renderer is useful only
   for a CPU control.
4. Run with V-sync off and `display.max_fps = -1` for throughput. A value
   of zero caps rendering at twice the refresh rate. On NVIDIA Windows
   runs launch `OpenCE.exe` with `display.nvidia_threading = "on"`. Check
   the startup log for verification before OpenGL initialization, the
   effective setting at driver startup and removal of any temporary
   profile. Separately compare normal
   V-sync, frame caps and queue limits for pacing and latency. Capture a cold
   start, map load, first traversal and first firing with a fresh application
   cache. Record whether the driver cache was warm or unknown. Never clear
   a player's driver cache. Repeat the route with warm caches and after a
   process restart.
5. For sustained comparisons use a moving first-person camera for at least
   180 seconds per scene, with a marked continuous combat minute. Run at
   least three paired repetitions alternating which backend runs first.
   Measure reference against itself first. Keep the same warm-up period,
   scene and settings. Report changed AI or event timing and repeat
   mismatched runs. Record thermal drift and outliers.
6. Retain run manifests, raw timings, summary, selected captures, failure
   logs and a command or input recording that reproduces each run. Remove
   disposable copies after each run, including interrupted runs. Check space
   before the next run. Do not commit map data or generated binaries.

### Frame measurements to add before comparing performance

Use an external presentation trace where available and a bounded,
preallocated diagnostic buffer for the engine's intervals. Add a common
frame number and view number at the renderer boundary. Timestamp CPU
start, simulation end, render preparation, submission, acquire waits,
fence waits and present return with a monotonic clock. Record actual
display events separately from CPU present calls. Correlate by ID.
Use delayed GPU timestamps where supported, with the device's valid bits
and time conversion. Report unsupported timings as unavailable. Never wait
on the current frame to print statistics.

| Per-frame group | Minimum fields |
| --- | --- |
| Identity | Run, backend, frame, view, monotonic nanoseconds, scene marker, loading or gameplay, cold or warm, effective feature mask |
| CPU | Simulation, culling, collision, shadow selection, translation, command recording, pipeline wait, upload preparation, acquire and present waits |
| GPU | Uploads, local shadow depth, sun, fixtures, model and BSP lighting, transparency, flares, post, HUD and final copy. Record whole-frame GPU time independently of overlapping ranges. |
| Submission | Actual draws, culled batches, target changes, resolves, copied pixels, barriers, queue submits, buffer wraps, spills, skipped draws and fallback reason |
| Reuse | Mirror and stream bytes, texture uploads, shader keys and misses, pipeline creations, descriptor writes, dirty faces, copied faces, redrawn tiles, selected lights and query age |
| Memory | CPU resident and virtual bytes, device and host allocations, pending retirement, staging peak, persistent shadows, descriptors, driver-reported heap use where available |

Check instrumentation overhead against an uninstrumented build. A
4.166667 ms frame is the whole 240 FPS interval. CPU and GPU stages can
overlap. Adding their individual times does not measure that interval.

### Workloads

| Scene | Required observations |
| --- | --- |
| Quiet first-person walk | Pan from a dense indoor view to a long outdoor view. Cross visibility boundaries, turn back, zoom, unzoom and revisit. Observe shader misses, terrain, LOD, sun transitions and frame pacing. |
| Heavy combat | Repeat a firefight with simultaneous plasma, muzzle flashes, shields, explosions, decals, smoke, particles, moving vehicles and a flashlight. Include sustained fire and cooldown. Log actual lights, casters, targets, shots and dynamic uploads. |
| Shadow stress | Keep the camera moving while a caster crosses a light, doorway, grating and cube seam. Include near, transition and distant shadows, scope changes, contact detail, stationary lights with moving occluders, more than eight competing emitters and a broken surface. |
| First encounter | Time startup, loading updates, first weapon effect, first new material, a BSP change and a second visit. Compare first-frame stalls, map preparation time and peak memory. |
| Readbacks and feedback | Six and seven flare candidates plus a dense pass, moving occlusion, mirrored views, water mip chains, camouflage, screen effects, clipping and partially cleared targets. Verify visibility age and count. |
| Split-screen | One, two, three and four views. Alternate projector masks, different skies, AA rectangles, bright bloom next to a dark view, menus and HUD per player. Check the cost and correctness of the last view. |
| Lifecycle | Cold start, menu, failed load, same-map restart, BSP switch, unload, return to menu, repeat, resize and shutdown. Exercise each ordered pair of Xbox, CE and MCC plus repeated loads of each. Log live resources after retirement. |
| Platform | Desktop focus, minimize, mode changes, SDR and HDR. Android suspend, rotate and resume under thermal load. Browser worker initialization, adapter refusal, tab background, memory pressure and device loss. Test dedicated server and null startup with no device. |

Start with shipping defaults, then the actual high-performance player
configuration. For each demanding route compare Classic with lighting off,
Classic with lighting on, Hard, Soft Fast and Soft PCSS with identical
emitters. Repeat at the original target resolution. Include 1080p and
1440p where supported. Cover 128 through 4,096 Modern and up to 1,024
Classic. Stress high resolutions independently of the 240 FPS claim.
Compare features individually and combined. Check desktop-only features
on desktop and each mobile or browser configuration against its own
reference. Do not substitute a lower resolution, fewer emitters or a
shorter shadow range to pass.

## Decision rule

Use ordered intervals `dt` in nanoseconds between consecutive frame events
of the same kind. Keep gameplay and loading as separate series. Report gaps,
duplicates and dropped presents. Reject incomplete traces. Compute using
full precision before rounding.

| Statistic | Calculation |
| --- | --- |
| Average FPS | `1e9 × number of intervals / sum(dt)`. Do not average instantaneous FPS. |
| Heavy minute | Count frame completions inside the premarked 60 s combat interval and divide by 60. Also report the slowest rolling 60 s in uninterrupted gameplay, with its start time. |
| 1% and 0.1% lows | Sort intervals longest first. Divide 1e9 by the mean of the slowest ceiling of 1% and 0.1% respectively. Report p50, p95, p99, p99.9 and maximum milliseconds separately. |
| Time below 240 FPS | An interval misses when `240 × dt > 1e9`. Sum the full duration of missed intervals and divide by total duration. Also give missed frame count and the longest contiguous missed run in frames and milliseconds. |
| Hitches | List the largest individual intervals, scene marker and coincident compilation, upload, queue, readback or simulation work. Correlation needs a controlled change to establish cause. |

Use the arithmetic mean of the repeat runs' average FPS as the retention
target for **each route and shadow mode**. Keep the first combat minute
as a separate comparison. Never pool scenes, filters or hardware.
Report each run, the reference spread and the median paired change.
Repeat ambiguous comparisons before claiming a gain or regression.
Use 240 FPS as a diagnostic threshold, including when the reference
falls below it. Check lows, worst minute, time and longest stretch below 240,
latency, stutters, memory and load times independently. A faster average
cannot excuse a new firing hitch. Compare GPU-limited and CPU-limited
scenes separately.

Reject a speed comparison with missing draws, degraded settings, a
different active device, incorrect coverage or an unmatched workload.
Retain side-by-side evidence and report any outstanding failure by platform.
Averages alone do not establish sustained performance.

As a check on the arithmetic, intervals of 4, 5, 6 and 4 ms give four
frames in 19 ms, about 210.53 FPS. The two middle intervals miss 240.
Their 11 ms account for 57.89% of elapsed time and form one 11 ms streak.
The reference test for exactly 240 uses the unrounded comparison above.

## Pixel comparisons

Compare the same input and intermediate attachments before comparing final
screens. Freeze simulation and camera for a diagnostic capture only. Match
the half-pixel convention, viewport, colour encoding and sample count.
Inspect both full frames and crops in motion. Use exact comparisons for
integer indices, stencil, masks and deterministic unfiltered samples.
For floating point and filtered colours record max error, percentiles,
spatial distribution and the worst differing region. Derive any tolerance
from reference repeats and a known numerical operation. Review visible
differences even if a global error metric passes.

- Cover triangle strips and fans, indexed and immediate quads, points, lines,
  constants, swizzles, signed bytes, cube and volume coordinates, quantized
  alpha thresholds, fog, depth writes, polygon offset and destination alpha.
- Exercise original and enhanced shading, every AA mode, reversed and forward
  main depth, anisotropy, screen scaling, model detail, HDR curves, calibration,
  colour depth, dither, bloom strength and surface masks. Test stale state by
  turning each option back off.
- Compare light and shadow producers and receivers separately. Cover world
  BSP, breakables, scenery, moving machines, bipeds, vehicles, equipment,
  weapons, first-person hands, held objects, foliage, alpha-cutouts,
  camouflage and shadowless objects. Include self-shadow exclusions,
  environmental terms, static and moving fixtures, shared and extra
  flashlight slots, sun tint and near filter settings.
- Check original Xbox and PC menus, loading, HUD meters and coverage, text
  atlas rollover, controller styles, mods, map-specific resource ownership,
  and overlays after a viewport change. Include equivalent content with a
  different name. Capture actual gameplay separately from successful loading.

## Radeon Soft shadows

The reported system was an RX 7600 with Adrenalin 26.12.1 and an i5-10400F.
The evidence is a player report and screenshots from December 2026. The
exact executable revision and full configuration are unknown. The
[GL fallback](../../port/linux/game/modern_shadows.c#L144) introduced in
`41f21cef7` means a current saved Soft preference can actually run Hard.

| Reported comparison | What it narrows down |
| --- | --- |
| Classic and Hard looked clean. Both Fast and PCSS showed grain. | Exercise shared Soft work and the two specializations. A PCSS-only change cannot account for both observations. |
| Disabling reversed main depth or AA did not clear the grain. Changing 1,024 to 2,048 did not visibly help. | Keep these as controls. Main depth and the shadow depth images are separate. |
| Fixtures off with sun on reduced grain. Sun off with fixtures restored brought strong grain back. | Sun alone cannot explain every case. Both switches changed between these two captures. Test all four combinations with fixed emitter inputs. |

The settings capture shows Soft PCSS at 1,024, sun, distant sun, tint and
fixtures enabled, detail range 16, default near filter and an extra flashlight
slot. Dynamic lighting options were reportedly held constant. The images
show localized speckle on lit walls and floors and under a vehicle.
They do not identify the responsible pass.

One supplied 1,920 × 1,080 plasma-lit wall image illustrates the scale of
the defect. In a 96 × 96 patch starting at (765, 270), 44.8% of interior
pixels differed from the mean of their four direct neighbours by more than
25 in at least one 8-bit RGB channel. A second patch at (152, 270) had
0.0%. Coordinates start at the upper left. This is a spatial diagnostic on
different material regions. It cannot distinguish intentional texture detail
from filter noise or substitute for a paired capture.

### Vulkan regression sequence

1. Leave the GL restriction and saved preference intact. Generate synthetic
   planes, oblique surfaces, a contact edge, a cutout, an empty map and
   moving occluders. Supply identical shadow depths to a scalar reference
   and the Vulkan receiver. Use `tools/test_flashlight_shader.py` for
   existing GL examples. Count mismatched pixels inside flat lit regions,
   in the penumbra and at edges separately.
2. For each of Hard, Fast and PCSS start with local cubes alone, then
   environmental projection, fixtures, flashlight and sun individually.
   Run sun and fixtures both off, either one alone and both on with local
   lights fixed. Repeat with moving poses and a static camera. Record
   resolved mode, active layer and light identity for each sample.
3. Capture unfiltered depth, receiver position, normal and gradient,
   blocker count, mean separation, radius, visibility and final blend.
   Inspect the first divergent value. Check finite arithmetic, empty rays,
   out-of-range samples, cube orientation, crop boundaries and subpixel
   coordinates. A deterministic fixed disk should repeat for identical
   inputs. A static spatial pattern may still be wrong.
4. Compare explicit scalar fetches to gathers, uniform loops to specialized
   searches and forced redraw to cached depth. Change one operation at a
   time. Check the [cube probes](../../port/linux/src/modern_shadows_gl.c#L1116),
   [fixture filter](../../port/linux/src/modern_spots_gl.inl#L16),
   [orthographic search](../../port/linux/src/modern_sun_shader.inl#L22)
   and [receiver reconstruction](../../port/linux/src/modern_environment_gl.inl#L233).
   These paths use different projections. Shared filter selection alone
   does not establish a shared arithmetic fault.
5. Confirm clean, correctly softened output and performance on a physical
   Radeon with the Vulkan build, ideally the reported device. Until then
   record Radeon Soft as unverified. NVIDIA output, a spoofed vendor string
   and another driver cannot establish the result. Keep any OpenGL fix
   separate from Vulkan rollout.

## Sign-off record

Use one row per revision, device, workload, effective profile and cache state.
Attach the run manifest, raw intervals, paired captures, validation output
and unresolved differences. A blank entry means untested.

| Platform | Reference | Candidate | Evidence required |
| --- | --- | --- | --- |
| Windows | Desktop GL | Vulkan | NVIDIA, AMD and Intel, firing, full shadow matrix, loading and presentation |
| Linux | Desktop GL | Vulkan | Mesa and proprietary drivers, window systems in use, pacing and memory tracking |
| Android | OpenGL ES | Vulkan | Physical device families, thermal soak, guest bridge, lifecycle and touch |
| Browser | WebGL 2 | WebGPU | Adapter support and refusal, worker, memory, tab lifecycle and fallback |

Record separately whether the build compiled, launched, loaded each map,
entered gameplay, completed the route and passed transitions. Include system
link and internet evidence separately where tested. Keep a previous
working renderer until the replacement has passed the corresponding checks.
