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
5. Check [visual parity before timing](#before-timing-a-windows-build).
   Use the [paired runs](#paired-runs) below. Measure reference against
   itself first. Keep the same warm-up period, scene and settings. Report
   changed AI or event timing and repeat mismatched runs. Record thermal
   drift and outliers.
6. Retain run manifests, raw timings, summary, selected captures, failure
   logs and a command or input recording that reproduces each run. Remove
   disposable copies after each run, including interrupted runs. Check space
   before the next run. Do not commit map data or generated binaries.

### Paired runs

Keep the four Windows routes and all three shadow modes. Use the same
camera for each pair, including the fixed firefight. Alternate which
renderer starts first. Keep the twelve original M0 averages unchanged.

* During iteration, check the affected scene first. Screen all twelve
  cases with 30 seconds per renderer. Include the event that triggered
  the change and use identical ticks on both sides. Check the workloads
  as soon as each run ends. Preserve a failed recording and retry only
  the invalid side when its partner is still valid.
* For a final comparison, use three paired 30-second runs per case.
  Rotate the windows across the opening, middle and late parts of the
  route. Keep the window times with the results. Compare against the
  corresponding reference windows as well as the frozen FPS target.
  Label short windows separately. Don't infer minute statistics or
  sustained performance from them. Keep valid full-length pairs already
  measured on the same build. They cover all three windows in one pass.
* Compare outliers with the observed spread of like-for-like reference
  runs. Check the original intervals around firing, changes of view and
  the first use of effects. Extend only the affected case when the FPS
  or pacing difference exceeds run-to-run variation. Use a continuous
  180-second route with a marked combat minute for extended runs. Keep
  all valid results. Never drop a slow run just because it is slow.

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
Report differences within the reference spread as inconclusive.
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

### Local lighting and Hard shadows

Use the [lighting captures](vulkan_renderer.md#comparing-local-lighting)
to compare both renderers and both face update policies. Check that the
object pass changes with the lighting mode, a shadow reaches the ground,
and cutouts reach the caster list. Count world faces separately from
view cubes. A run with zero view cubes cannot establish that the weapon
and hands received their own depth. Exercise the copy and world-only
draws separately with the presentation test's `--local` option.

For the moving Two Betrayals run, check the tick of the door switches
and the transition to real time before comparing the combat interval.
Using the same route file and random seed alone can still produce
different battles if a frame stall changes when an input takes effect.
Compare the camera, firing, live units, projectiles and lights at the
same ticks. Keep the cold run and record any stalls separately. Repeat
the timed pair if the workloads diverge. Keep isolated local lighting
results separate from the [frozen Windows runs](opengl_m0.md).

## Graphics settings in M8

Inventory the display settings in `port_config.c` and the video menu
generator against their actual OpenGL callers. For each supported option
record the saved value, effective value, application point (immediate,
map change or restart), inputs and visible effect. Compare the same
transition on Vulkan and OpenGL, including a return to the original
setting and a fresh launch. Check defaults, every discrete choice and
the endpoints and a middle value of each slider. Include unsupported
combinations and hardware limits. Check the fallback and menu state.

Capture each effect on content where the OpenGL control visibly changes.
Two unchanged pictures cannot prove that an enabled effect works. Also
check a negative control where the effect should leave the picture alone.
Compare intermediate images as well as final output and check the HUD,
menus and adjacent views for leakage. Repeat with AA, colour depth,
dithering, resolution scaling and HDR combinations that affect the pass.

For Bloom, test off, default, strong and stronger (0, 1, 1.25 and
1.5 in the OpenGL renderer) with Surface Bloom off and on, in SDR and
HDR. Check the menu, saved strings, legacy boolean values in
`config.toml` and the `HALO_BLOOM` override. Both boolean inputs must
still select default for true and off for false. Include a bright highlight,
brightly lit sand and an ineligible surface in the same view. With Bloom off, toggling
Surface Bloom must leave the picture unchanged. At each active strength
compare the highlight, surface mask, blur and composite. Disable Bloom
while Surface Bloom is selected, then re-enable it and change maps.
Check that the selection survives as it does on OpenGL and no pixels
remain from the previous mask. Check HDR display output separately on
capable hardware.

Use repeated tread marks on reflective ground to check HDR. Compare the
back buffer immediately after decals and again after reflections. Alpha
must stop at one while RGB can exceed one. Verify that the second pass
leaves depth, stencil and visibility counts intact. Check that a nonfinite
channel cannot spread through Bloom. Compare Neutral with HDR enabled
and no curve specified, then select each curve explicitly. Check the
paper white scale, peak ring, OK, Cancel and restart on an HDR display.
Record SDR fallback separately.

Repeat a visible impact with Classic, Basic and Advanced decal projection.
Keep the impact point, target pose and camera fixed for the comparison,
then move the target through several frames. Verify that the control
changes the intended receivers and leaves level and item behaviour
alone. Include a map change and a return to Classic. Run these additional
checks separately from the frozen routes so the original settings and
performance targets stay comparable.

### Before timing a Windows build

Run the two short 2× MSAA comparisons first. Use the east-facing
Bigass Tropical route with Soft Fast and the moving Two Betrayals
firefight with PCSS. The first caught a difference in the sun pass
that disappeared in the screenshot. The second caught one in diffuse
lighting that survived the conversion to a 10-bit window.

Use the same routes and graphics settings as the timing builds with
a fixed simulation step and one frame in flight for comparison. Verify
the OpenGL driver thread at startup. Match the gameplay trace, five
screenshots, all 19 passes of the selected frame, the four Bloom
images and the window. Compare each channel at its stored precision.
Check the Surface Bloom mask separately where the scene draws one.
Stop at the first missing or differing result and name the pass.

Compare the local random stream as well as the gameplay seed. In the
fixed firefight, a pending decal texture could skip insertion at tick
522. The next particles then used different random numbers even with
the same player position, camera, projectile count and gameplay seed.
Only the effects capture waits for the decal bitmap. Preserve the game's
ordinary asynchronous request when timing.

Repeat for the other ten route and shadow combinations before starting
the timed runs. Record the source revision, local changes, executable
and shader hashes, route definitions and display settings. A change to
the rendering inputs invalidates the comparison. Use the normal frame
queue and clock for the timed runs and keep capture work out of them.

## Checking OpenGL workarounds

Trace the failure which led to each workaround. Reproduce it on the
affected configuration where possible, keep the working OpenGL run as
a control and test Vulkan against the same observable result. Record
the GPU, driver, settings and duration. A different implementation or
a clean validation log alone cannot close a hardware issue. Leave a
case open if the original conditions are unavailable.

| Failure and OpenGL control | Vulkan check | Evidence still needed |
| --- | --- | --- |
| Radeon RX 9070 firing stalls when replacing stream storage. OpenGL rotates buffers. | Reuse each slot's mapped vertex and index storage only after its fence. Change contents at the same CPU address, wrap the slots, then measure cold and sustained firing. | The presentation stripes and Windows firefight exercise reuse on NVIDIA. Repeat on the RX 9070 with its original driver and record the longest stalls. |
| AMD query names could repeat or be zero. Copying visibility counts to a buffer also lost lights and flares. OpenGL checks names and reads completed queries on the CPU. | Check pool creation, wait for completion before reading results on the CPU and compare visibility histories. Include repeated slots, a fully hidden target and a 4,097-draw overflow. | Recheck counts and flare stability on the affected AMD driver. |
| Intel on Windows could stall for 50–60 ms every sixth frame. OpenGL limits queued frames with fences. | Check fence reuse with one, three and eight slots, resize and toggle V-sync. Plot individual intervals and check for a repeating stall. | Capture the Windows Intel trace. A high average on another GPU cannot rule out periodic stalls. |
| Long uninterrupted runs of small draws could hang Mesa Intel graphics. OpenGL inserts periodic barriers. | Exercise long effects sequences and inspect device status and driver reset logs on an isolated Intel test system. | A short overflow test or a run on llvmpipe cannot establish Intel hardware stability. |
| NVIDIA OpenGL threading changes draw throughput. The reference uses the profile for OpenCE.exe. | Verify threading in the OpenGL startup log. Compare the same offline workload, frame intervals and queue depth with Vulkan command recording enabled and disabled. | Repeat the full performance matrix with the finished renderer. |
| Radeon Soft shadows could speckle. OpenGL restricts Soft on affected renderers. | Run the [Soft regression sequence](#vulkan-regression-sequence) with both filters and verify the effective filter in each run. | A Hard fallback cannot count as a Soft pass. Radeon remains unverified. |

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
