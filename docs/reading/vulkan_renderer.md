# Apollo Vulkan architecture and migration plan

Migration from `testing` at `398e96e0e`. Read the [OpenGL audit](opengl_renderer.md) for the current
behaviour and the [validation protocol](renderer_validation.md) for the
conditions to advance. The [Windows M0 targets](opengl_m0.md) are frozen.
The [standalone 32-bit probe](#running-the-desktop-probe) checks indexed
draws, depth, stencil, multisampling and resizing offscreen. It also
checks a [synthetic Soft receiver](#m2-textured-draw-and-soft-receiver)
and [compares NV2A draws](#m3-offscreen-draw-comparisons) with the GL
translators. Desktop releases default to [Auto](#renderer-selection-after-m8)
from M9. See [M4 desktop integration](#m4-desktop-integration) for build
instructions, comparisons and open checks.
The [delivery order](#delivery-order) ends with a single integration
branch for OpenCE in [M12](#m12-integrate-the-vulkan-milestones-for-opence).

**Build a native Vulkan implementation behind the existing Xbox Direct3D 8
interface.** Preserve draw order and reuse Apollo's interpretation of Xbox
data. Keep OpenGL operational through the comparison period. Retain the
measured OpenGL average for each route and shadow mode, including heavy
combat with dynamic lighting. Track time below 240 FPS separately.

Deliver 1:1 parity on Windows and Linux first. Include Android
Vulkan and browser WebGPU against their respective shipping GLES and WebGL 2
paths. Existing platform differences are in the [audit](opengl_renderer.md).
Keep PS5 work deferred until desktop parity is signed off. It is outside
this implementation and test matrix.

## Ownership and integration

```text
Xbox rasterizer and port features
    D3D8 calls, inline render state, resource headers, existing feature calls
    Draw-time interpretation of NV2A state, geometry and texture descriptions
        OpenGL device and existing GLSL output       reference
        Vulkan device and SPIR-V output              native targets
        WebGPU device and WGSL output                browser target
```

Start with the existing D3D8 entry points. Use one implementation of each
public symbol per test executable. A build selecting Vulkan must link without
a GL context, including HUD, text and the loading screen. Keep the current GL
build unchanged by default. Add runtime selection only after both devices
can render the same full frame. Then select once at startup and dispatch at
D3D operations and feature boundaries. Avoid a virtual call for every state
word. Never run both devices against one set of live engine globals.

| Owner | Responsibility and smallest useful change |
| --- | --- |
| `source/` and [port D3D8 declarations](../../port/include/xdk/xdk_d3d8.h) | Keep call sites, calling conventions, inline state, render constants, time and CPU layouts. Treat shader and texture bytes as inputs. No format-specific rendering branch in the engine. |
| [D3D resources](../../port/linux/src/d3d8_resources.c) and [xgpu.h](../../port/linux/src/xgpu.h) | Keep the original guest headers and locks. Separate declarations that need `gl.h` only when the second build consumes a type. Do not turn GL names into a common resource type. |
| [Device](../../port/linux/src/d3d8_gl.c) | It currently owns both CPU policy and GL execution. Extract a shared calculation only with a second caller and a differential test. Start with the state consumed by one indexed draw. Keep GL binding caches and workarounds private. |
| Proposed `port/linux/src/d3d8_vk.c` and Vulkan support files beside it | Own Vulkan dispatch, device, resource tables, command recording, pipeline cache, query history and destruction. Split by actual lifetime and caller. Match the port's C and 32-bit ABI. Keep large allocations off the stack. |
| [Vertex](../../port/linux/src/nv2a_vsh.c) and [pixel](../../port/linux/src/nv2a_psh.c) translators | Retain field decoding, register semantics and tested pattern recognition. Generate target-specific code from the same facts. Keep GL source and disk keys stable when a Vulkan-only option changes. |
| [Shadow selection](../../port/linux/game/modern_shadows.c) and [lighting](../../port/linux/game/plasma_lighting.c) | Preserve CPU decisions, collision, interpolated poses, budgets, exclusion rules and fallback. Implement a Vulkan depth and receiver path behind the existing operations. Separate GL-only uniform initialization from feature inputs. |
| Texture owners and UI | Keep Xbox and CE loading and conversion in their present paths. MCC owns its bridge, image metadata, decoding, environment adjustments and cleanup. Each supplies validated pixels to the selected uploader. HUD, text, menu art and masks must release through the creating backend. |
| Platform code | SDL owns the desktop window, input, timing and audio coordination. Platform code supplies surface creation, supported presentation and lifecycle. Vulkan owns the GPU queue. Keep GL driver threading and GL context creation out of Vulkan startup. |

Inventory unguarded GL uses with `git grep -n -E 'SDL_GL_|gl[A-Z][A-Za-z0-9_]*\(|xgpu_gl_' -- port/linux port/windows port/android port/web/src`.
Also check the reverse direction with `git grep -n -E 'd3d8_gl_|xgpu_|modern_shadow' -- source port/linux/game`.
A green link with unused functions stripped does not prove feature isolation.
Check the selected build graph, imported symbols and a live run with no GL
context. Keep the null renderer independent of GPU libraries.

## Running the desktop probe

| Step | What the probe checks |
| --- | --- |
| M1.1 | [Build](../../tools/vulkan_build.py) a separate x86 executable. Compile the vertex and fragment fixtures with `glslc` and check both with `spirv-val` for Vulkan 1.3. |
| M1.2 | [Inspect the adapters](../../port/tools/vulkan/vulkan_device.c), report their capabilities and select one with the required features and graphics queue. |
| M1.3 | [Record and submit](../../port/tools/vulkan/vulkan_frames.c) one primary command buffer per slot on a single graphics queue. Verify the recorded event after the slot fence signals, then reset the slot for reuse. |
| M1.4 | [Allocate](../../port/tools/vulkan/vulkan_resources.c) a colour image, a depth/stencil image and a mapped readback buffer per slot. The draw also needs mapped staging and device-local geometry. |
| M1.5 | [Clear and read back](../../port/tools/vulkan/vulkan_render.c) a 256 × 128 RGBA8 image. Check every channel after the fence signals. |
| M1.6 | [Upload and draw](../../port/tools/vulkan/vulkan_triangle.c) an indexed triangle with the compiled shaders. Compare coverage and interpolated colour with the CPU result. |
| M1.7 | Draw overlapping layers with forward and reversed depth. Check stencil writes and comparisons, then resolve the multisampled colour image and verify its edge pixels. |
| M1.8 | Resize each slot after its fence signals. Check allocation limits, rollback, cleanup and submission failure with other slots outstanding. |
| M1.9 | [Run the desktop checks](#m19-desktop-sign-off) on 32-bit Windows and Linux builds and compare matching RGBA readbacks. |

Run these commands from the repository root with Python, Ninja and
Clang on the path. Windows needs the x86 MSVC libraries and LLD.
Linux needs the i386 development libraries. Use native i386 structure
alignment at the Linux driver boundary. The game's `-malign-double`
would change the stride of the Vulkan memory heap array.

```sh
python tools/vulkan_build.py
python tools/vulkan_build.py --check
```

Use [Vulkan SDK](https://vulkan.lunarg.com/sdk/home) headers and host
shader tools. The build checks `VULKAN_SDK`, then `build/vulkan/sdk`,
then the system include and tool paths. Only the probe loads Vulkan.
The driver, loader and validation layer must match the 32-bit process.
On Windows the checks use the SDK's `Bin32` when its validation manifest
is present and `VK_LAYER_PATH` is unset. Otherwise set `VK_LAYER_PATH`
to the directory containing the x86 layer manifest if the loader cannot
find it. A 64-bit layer cannot validate this executable.

For the Windows run we used SDK 1.4.309.0 and built
[Khronos validation](https://github.com/KhronosGroup/Vulkan-ValidationLayers/blob/vulkan-sdk-1.4.309.0/BUILD.md)
from tag `vulkan-sdk-1.4.309.0` with the Win32 toolchain and its pinned
dependencies. The local SDK under `build/vulkan/sdk` contains the headers,
host tools and the layer DLL and JSON in `Bin32`. No registry change or
game build option is needed.

Run `build/vulkan/vulkan_probe` (append `.exe` on Windows) with
`--list` for the inventory. By default the probe prefers discrete,
then integrated GPUs, then other devices, then CPU drivers. The first
eligible device of a given rank wins. Use `--device INDEX` to require a
particular adapter from that run's inventory. Add `--frames COUNT` for
a specific number of submissions and `--validate` to require the layer
and debug messenger. A direct run needs the same layer path as the checks.

Choose `--clear`, `--triangle`, `--depth`, `--reversed-depth` or one of
the [M2 draws](#m2-textured-draw-and-soft-receiver) to render.
Run from the repository root to load the compiled shaders from `build/vulkan`.
In these modes add `--capture FILE` to write the first verified frame as tightly packed
RGBA bytes in row order. Without a rendering mode the probe runs only
the queue test. No window, game data or display is needed.

The [checks](../../port/tools/vulkan/check.py) exercise invalid arguments,
an absent adapter, automatic and explicit selection and 1, 4, 9 and 4,096
queue submissions. They also run 65 clears and 4,096 indexed draws and
save `clear.png` and `triangle.png` in `build/vulkan`. They request
synchronization validation unless the caller has set `VK_LAYER_ENABLES`.

The three slots use dedicated allocations at offset zero. While the size
stays fixed each slot reuses its allocations and mappings. The triangle
fixture varies the background and vertex colours on reuse
to catch stale data. The triangle covers 9,216 pixel centres. Its diagonal
misses all sample centres, and the interpolated colours avoid rounding ties.
The CPU checks all 32,768 pixels per frame. The capture check separately
counts covered pixels and checks each row's span.

### Depth, stencil and resize checks

Both depth modes accept `--samples 1|2|4|8` and `--resize`. For example,
run the following commands from the repository root after building.

```sh
build/vulkan/vulkan_probe --depth --samples 4 --resize --frames 48
build/vulkan/vulkan_probe --reversed-depth --samples 4 --resize --frames 48
```

The violet rectangle writes depth and stencil 1. The orange rectangle
is farther away. Where its depth test fails it increments stencil to 2.
The nearer cyan strip draws only where stencil equals 2. Reversing depth
changes the clear value, vertex depths and comparison. The resulting
colours must agree at every pixel.

The probe checks the common colour and depth/stencil sample counts for
the chosen formats. It needs standard sample locations for this multisample
test. At the right edge of the violet rectangle, one additional sample per
row falls inside at 2×, 4× and 8×. Each count therefore gives a distinct
average. The checks compare each frame to the CPU result, compare the
first forward and reversed captures byte for byte, then save
`build/vulkan/depth-<count>x.png` for each supported count.

Every three submissions the resize test cycles through 256 × 128,
127 × 73, 1 × 1, 8 × 8 and 320 × 192. Each slot waits for its own
fence and checks the old readback before replacing its attachments.
The pipeline, geometry and upload buffers survive the change. The 1 × 1
case checks a clear with empty layer rectangles. Unchanged sizes reuse
the existing attachments. Zero and oversized extents are rejected before
allocation. These bounds apply only to the fixture.

The [failure test](../../port/tools/vulkan/vulkan_failure_test.c) limits
live allocations so replacement images succeed and their readback buffer
fails. It checks the old handles and mapping, retries with room for the
buffer, and checks that teardown returns the allocation count to zero.
It also forces event creation and submission failures, exercises flush
and invalidate by masking the coherent flag, and injects device loss on
submission. The test stops that batch, destroys the device and repeats
with a fresh one. These are simulated failures. Physical device loss,
exhausted GPU memory and noncoherent hardware remain untested.

### M1.9 desktop sign-off

The offscreen fixture passed on both builds. Run `python tools/vulkan_build.py --check`
on each machine. Compare the printed SHA-256 digests of the first verified
RGBA frame for each shared case. Hashing the raw pixels avoids differences
between PNG encoders. Both builds also checked every frame against the CPU
result, including 65 clears and 4,096 indexed triangles.

| Build and Vulkan implementation | Depth samples tested in both directions | Depth matrix frames | Slot resizes | Validation errors |
| --- | --- | ---: | ---: | ---: |
| Windows x86, Clang 23.1.4, GeForce RTX 5070 Ti, driver 621.47, Vulkan 1.4.357 | 1×, 2×, 4×, 8× | 384 | 360 | 0 |
| Debian 12 i386 userspace, Clang 14.0.6, Mesa 22.3.6 Lavapipe, Vulkan 1.3.230 | 1×, 4× | 192 | 180 | 0 |

The Linux build and tests ran inside a temporary QEMU guest with an
amd64 kernel, the i386 Vulkan loader and Khronos layer 1.3.239. The guest
used software rendering. The checks confirmed rejection of unsupported
2× and 8× requests. The clear, triangle, 1× and 4× captures matched
Windows byte for byte. An additional 603-frame reversed-depth run
completed 600 slot resizes on each platform at 8× on Windows and 4× on Linux.

The original 4× case lost the partially covered column on Mesa at
(160, 16). Keeping the viewport at the full target size and placing the
fractional edge in the [vertex positions](../../port/tools/vulkan/layers.vert)
fixed the mismatch with the same expected colours. Separate negative tests
caught a wrong index, missing upload barrier, inverted depth comparison,
missing stencil increment and incorrect coverage. Removing the upload
barrier in an isolated Linux build produced both expected read hazards.

This signs off the offscreen fixture only. Linux hardware drivers,
presentation, swapchain resizing, game shaders and gameplay performance
still need their own checks.

### M2 textured draw and Soft receiver

Run `python tools/vulkan_build.py --check --gl` for the desktop comparison.
Add ModernGL to the Python environment, provide OpenGL 4.5 (EGL on Linux)
and set `SDL3_INCLUDE` to the directory containing `SDL3/SDL_opengl.h`
if the compiler cannot find it. The GL helper uses the port's own
[vertex](../../port/linux/src/nv2a_vsh.c) and
[pixel](../../port/linux/src/nv2a_psh.c) translators.
Without `--gl`, `--check` still exercises the Vulkan and CPU paths.
All of these checks run offscreen.

The build reads entry 58 from the [January vertex program table](../../source/rasterizer/xbox/rasterizer_xbox_vertex_shaders.c).
Each local draw file contains its header and seven instructions, then
the texture modes and final combiner ABCD and EFG words, all little-endian.
The vertex program is from the game. The two final combiner configurations,
vertex stream, constants and textures are test inputs. Keep these generated
files in `build/vulkan`.

| Probe arguments | What to check |
| --- | --- |
| `--reference` | Offline Vulkan GLSL for the original transform and modulated colour. |
| `--nv2a build/vulkan/modulate.bin` | Four DPH rows transform v0. MOV copies v8.xy to oT0. PROJECT2D samples an 8 × 8 RGBA8 texture. RGB is t0 × final c0 and alpha is t0.a. |
| `--nv2a build/vulkan/texture.bin` | Pass through the sampled colour. The final combiner alone changes. |
| `--nv2a build/vulkan/swapped.bin` | Exchange the first two DPH constant selectors. The position and orientation change. |
| `--soft` | A 64 × 64 R32F map with a straight blocker. Red, green and blue record the blocked fraction for Fast, PCSS and Hard at two receiver depths. |

The [decoder](../../port/tools/vulkan/nv2a_decode.c) accepts only the
tested instruction forms. As in the GL translator, the MUL/RCC and MAD
viewport sequence preserves the earlier clip position. The fixture sets
the viewport constants so that the half-pixel adjustment cancels. Vulkan
uses a negative viewport height. The GL check reverses readback rows.
The four rows and final colour occupy 80 bytes of push constants.
Three fenced slots each own a staging range, image and descriptor set.

The [runtime writer](../../port/tools/vulkan/nv2a_spirv.c) bounds each
module to 512 words. The check exports each shader pair for `spirv-val`.
The probe translates the draw again in memory on a cache miss. No compiler
process or shader file is needed for the translated draw. Supply two
`--nv2a` arguments to alternate inputs. The cache compares every decoded
row and the final combiner within one device, layout and fixed pipeline
configuration. It holds at most two pipelines until the run drains.
Changing texels and colour constants must reuse them. This measures
application pipeline reuse within a run. Driver cache persistence across
launches remains untested.

The [Soft fixture](../../port/tools/vulkan/soft.frag) uses
`shadow_environment` from [Apollo's filter](../../port/linux/src/modern_sun_shader.inl).
The [scalar check](../../port/tools/vulkan/vulkan_texture.c) derives the
bilinear ramp from the edge and the filter's horizontal offsets. Explicit
rounding before RGBA8 storage kept the one-byte differences seen near
quantization boundaries out of the comparison. Every byte must match.
The [Radeon regression sequence](renderer_validation.md#vulkan-regression-sequence)
still needs the other light families, moving scenes and affected hardware.
The GL restriction stays in place.

On Windows with the RTX 5070 Ti and on Debian i386 with Mesa software
drivers, the four captured frames matched GL, the CPU and each other. The
modulated draw also matched the offline Vulkan reference. Each workload
ran for 67 frames. Two distinct draws in alternation gave two misses and
126 hits in 128 frames. Repeating the same key gave one miss and 127 hits.
Malformed inputs failed before opening Vulkan. A rejected replacement
preserves the previous program. If the writer runs out of space, neither
shader has a usable word count. The [failure test](../../port/tools/vulkan/vulkan_failure_test.c)
also fails creation of the second pipeline while the first draw is
outstanding, then checks cleanup and counts pipeline creations on retry.
These results cover a narrow shader subset. They establish no in-game
performance or presentation result.

### M3 offscreen draw comparisons

Run `python tools/vulkan_build.py --check --gl` with the desktop
prerequisites above. The [draw checks](../../port/tools/vulkan/draws.py)
generate a local batch, run both backends and compare every RGBA byte
in each 256 × 128 frame. A mismatch reports the draw, pixel, channel
and values. Without `--gl`, the checks still verify conversion, coverage,
resource changes, depth and rejected inputs.

| Input | What the comparison exercises |
| --- | --- |
| 67 vertex programs from the Xbox table | The [runtime decoder](../../port/tools/vulkan/nv2a_draw.c) lowers the guest words to operands for [draw.vert](../../port/tools/vulkan/draw.vert). Eight vertical strips show diffuse, specular, four texture coordinates, clip position and fog. A fixed quad keeps outputs visible even when synthetic constants would place the geometry outside the viewport. Separate draws use program 58's actual position, both depth directions and a changed projection. |
| 18 texture stage modes | [draw.frag](../../port/tools/vulkan/draw.frag) samples a surface, two volume slices and six cube faces. Tests include dependent reads, bump luminance, clip, signed inputs, kill, dot mapping and replacement depth. The GL switch has no BRDF implementation. The probe rejects that mode. |
| Register combiners | Exercise input and output mappings, simultaneous RGB and alpha reads, per-stage constants, dot products, both mux selectors, eight stages and the final combiner. |
| 19 vertex element formats and 10 primitives | [Geometry](../../port/tools/vulkan/nv2a_geometry.c) converts the diffuse element with the other registers supplied as floats. Check arrays, nonzero base and 16-bit indices, immediate register retention, late writes and fixed transforms. Compare the expanded lists against GL's own primitives. |
| 54 texture format codes | The build extracts the CPU conversion routines from [xbox_textures.c](../../port/linux/src/xbox_textures.c). Independently generated RGBA values check every pixel, including swizzled and pitched rows, P8, DXT and YUV. The volume and cube checks use synthetic layers derived from the decoded level. |

The [batch reader](../../port/tools/vulkan/vulkan_draw.c) checks the
whole file before device selection. Use `--draws FILE --capture OUTPUT`
to replay a batch. Each [record](../../port/tools/vulkan/nv2a_draw.h)
is a little-endian snapshot with up to eight vertices, 136 instructions
and an 8 × 8 level. The record count sets the submission count, up to
1,024. The output contains all frames in submission order. These are
fixture bounds. They impose no limits on the game.

Each fenced slot has one mapped upload allocation for the draw, a
device-local buffer for constants, vertices and indices, and persistent
image bindings. Compare the last submitted bytes before reusing a range.
A changed owner or address invalidates the geometry and texture mirrors.
Locks return CPU pointers, including when decals write through a read-only
lock. The [failure checks](../../port/tools/vulkan/vulkan_failure_test.c)
exercise partial writes, palette updates, out-of-range locks, a failed
second pipeline and a failed cube allocation after a slot is complete.

The batch builds one pipeline per topology in use. Constants can change
without redecoding the vertex program. The general shaders compile to
SPIR-V at build time and execute the translated instructions at run time.
The specialized M2 emitter remains available. Neither path launches a
compiler while drawing.

Line batches require Bresenham support through `VK_EXT_line_rasterization`.
The GL reference uses the game's upper-left origin and zero-to-one depth.
The line viewport breaks pixel-centre ties towards the upper left. For
Mesa llvmpipe a specialization constant matches GL's dot product addition
order. At an exact texel boundary the other order selected the adjacent
texel on Mesa 22.3.6. Compare each driver against its own GL result.
Intermediate rounding can differ between drivers.

The Windows x86 run on an RTX 5070 Ti and the Debian i386 run on Mesa
software drivers each matched all 229 GL frames byte for byte with zero
Vulkan validation errors. Across drivers the projected quad and DXT5
captures matched exactly. The program 58 strips and bump luminance
captures differed by at most one step per 8-bit channel.
Each batch needed 124 state uploads, 78 geometry
uploads and 65 texture uploads. Fifteen malformed batches failed before
device selection. The M2 stress run retained two pipeline misses and
4,094 hits. In isolated Windows copies the lock check caught each
deliberately omitted comparison for owner, vertex bytes and palette.

These comparisons use synthetic inputs and quantized outputs. A strip
samples only part of a varying's range. The checks do not establish
gameplay parity, streaming throughput, live resource lifetime across maps,
presentation or Radeon Soft shadow behaviour. M4 is the first desktop
game integration. The twelve Windows OpenGL averages remain the targets.

### M4 desktop integration

M4 selected the renderer at compile time. From M9 the desktop Vulkan
build includes both renderers. The GLES builds keep their existing
device. The dedicated server requires no display or Vulkan ICD.

For the desktop build, put `glslc` and `spirv-val` on PATH and install
Vulkan development headers. Set `VULKAN_SDK` if the compiler cannot find
them. The build compiles and validates 16 SPIR-V modules. Keep the
resulting `vulkan-shaders.bin` beside its matching executable. The
game checks each module against the size and checksum from that build.
Use the usual desktop toolchain and SDL3 dependencies. On Windows use
the SDK's 32-bit layer directory for diagnostics. On Linux use an i386
loader, driver and layers for the 32-bit game. The current device needs
Vulkan 1.3, dynamic rendering, precise occlusion queries, sampled image array indexing, BC textures,
D32 float with stencil, 23 sampled images per stage and descriptor set,
an SDR transfer destination and one queue that
supports graphics and presentation. The prototype also requires
`VK_EXT_non_seamless_cube_map` with `nonSeamlessCubeMap`. Without it
the device cannot reproduce the desktop GL cube filter. On llvmpipe
`VK_EXT_provoking_vertex` selects the last vertex as in GL when supported.

```sh
python configure.py --release --portable --vulkan
ninja windows
# Linux, with the distribution's 32-bit SDL3 and Vulkan development packages
python3 configure.py --release --lto=off --pgo=off --android=off --vulkan
ninja linux
```

The executable paths are unchanged. Set `HALO_RENDERER=vulkan` or
`HALO_RENDERER=opengl` to test a particular renderer. Omit `--vulkan`
and rebuild for an OpenGL-only executable.

#### M4.1 Reproduce the same scene

After building the desktop game with both renderers, run
[build_capture.py](../../port/tools/vulkan/build_capture.py) with the
corresponding configuration still active. It uses the build's flags,
compiles private copies of the affected translation units and links a
separate diagnostic executable. No clock, seed or capture overrides enter
the regular build. Do not distribute or benchmark the diagnostic binaries.

```sh
python configure.py --release --portable --vulkan
ninja windows
python port/tools/vulkan/build_capture.py
python port/tools/vulkan/check_game.py build/vulkan/windows-vk-capture/OpenCE.exe build/vulkan/windows-vk-capture/OpenCE.exe assets/maps build/m4-comparison
```

The comparison requests each renderer explicitly. Give the same executable
for both runs, or use a separate OpenGL-only reference for the first.
On Linux use the Vulkan configuration above and `ninja linux`. Run under
Xvfb with GLX using `build/vulkan/linux-vk-capture/opence` for both
runs. Install the matching 32-bit
validation layer. On Windows the executable name keeps the NVIDIA
OpenGL profile applicable. Check the driver log for its startup state.

[check_game.py](../../port/tools/vulkan/check_game.py) stages just the
two Xbox maps, the runtime files and a generated 320 by 240 loading
pattern in disposable directories. It prints map hashes, uses hidden
windows and starts the menu or a local map from init.txt. It disables
online play, public advertising, UPnP, clipboard joins, community downloads
and updates, and sets loopback addresses. No hosting or joining is needed.

A load can present extra frames and advance the local random stream.
The diagnostic resets that stream at map entry. Audio permutations use
a separate seed because playback time varies even with a dummy device.
The diagnostic fixes the menu plasma and flashing phases and holds
loading progress halfway through its sweep.
The first two feedback copies are samples -1 and -2. The other samples
are fixed-step game ticks 60, 100 and 140. The log maps these to actual
present numbers. The diagnostic asks to quit at tick 140. The 45-second
timeout in the game is a safety limit. A missing tick fails the comparison.

Two runs per renderer must have the same random streams and repeat their
own RGB values before a cross-renderer result is meaningful. The test
fails on missing, blank, unstable or different captures and reported
validation errors. The count above four channel levels is diagnostic.
One changed channel still fails. Compare the actual back buffers and
inspect presentation separately. A matching tick and seeds cannot prove
that every draw input was identical.

Use the same command with `--transitions` and a fresh output directory to
exercise map changes. It restarts Blood Gulch, returns to the menu, tries
to load a missing Custom Edition map, checks the refusal and reloads
Blood Gulch before returning to the menu. Both renderers must reach
tick 60 in each scene in order. The test needs only the two Xbox maps.

#### M4.2 Match the device state

The Vulkan loading path now records the front buffer request before
returning and clears a newly allocated feedback image to opaque black.
The fixture exposes both a missing feedback copy and the nonzero border
of the loading mask. For linear two-dimensional masks the fragment shader
adds the missing border contribution to the transparent-black sample.
The vertex shader applies the same widescreen UI shift, viewport arithmetic
and reversed depth bias as OpenGL. Polygon slope bias scales with the
target. Explicit clear rectangles follow the UI shift. A viewport-only
clear stays within the player's view.

#### M4.3 Presentation and M4.4 Resource reuse

* [The D3D8 device](../../port/linux/src/d3d8_gl.c) still owns the
  game's declarations, shader slots, immediate vertices, transforms,
  surfaces and inline state. [The Vulkan draw path](../../port/linux/vulkan/d3d8_vk.inl)
  snapshots them, binds the referenced vertex range and translates
  blend, depth, stencil, sampler and colour masks. Partial channel clears
  use a masked draw. The fragment shader samples up to four live stages
  and applies the existing meter coverage and threshold rules.
* [The texture upload adapter](../../port/linux/vulkan/texture_upload.h)
  keeps the CPU cache, page watches, palettes, mip chains, HUD overrides
  and text atlas with their original owners. Vulkan receives the converted
  data. GL device readiness remains false and SDL loads no GL entry points
  for this path.
* [The native device](../../port/linux/vulkan/vulkan.c) owns queues, images
  and presentation. The configured one to eight frame slots reuse mapped
  streams and descriptor pools. A zero limit uses two slots to protect
  mapped data. A slot waits for its fence before reuse. Images retired by
  the game survive until the submitting slot completes. Targets follow
  guest addresses and reset on map preparation.
  Dynamic rendering ends before transfers. The presentation semaphore belongs
  to the swapchain image. The existing SDL loop selects the swap interval.
  Swapchain replacement waits for the device. Debug screenshots wait for the
  submitted copy. Neither path measures steady-state throughput.

Each command buffer starts with an empty descriptor cache. Matching
image views, samplers and uniform buffer can reuse a descriptor set.
A dynamic byte offset selects fresh constants for each draw. Image
transitions still happen on cache hits. Redundant pipeline binds are
skipped. The existing anisotropic filtering setting respects the device
limit and the exclusions for rendered textures, HUD replacements and
palettised bump maps.

The device checks surface capabilities on a size change or suboptimal
result. When the old chain is usable and the surface extent and transform
are unchanged, it can continue without draining the queue. An out-of-date
chain or swap interval change still forces replacement.

[The presentation test](../../port/tools/vulkan/present_test.c) uses the
live device without maps. Build it with the desktop SDL3 and Vulkan
headers and the game's `vulkan-shaders.bin` beside the executable. Run in a
scratch directory because the test writes `feedback.bmp`. For example,
on Linux under Xvfb after a Vulkan build, from the repository root:

```sh
clang -m32 -std=gnu89 -O2 -Ibuild/linux -Iport/linux/vulkan -Iport/tools/vulkan port/linux/vulkan/vulkan.c port/tools/vulkan/present_test.c -lSDL3 -o build/linux/present
cd build/linux
VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation VK_LAYER_ENABLES=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT ./present 3
```

Check the exit code and the validation log. For each queue setting the
test runs 120 frames, exercises three size changes, alternates the swap
interval and retires targets every seven frames. It alternates a dependent
texture lookup with indexed draws that rewrite one address. After each group of
30 frames it checks every pixel of a cropped two-colour feedback image.
In M4.6 the indexed stripes differ by one combiner input. Reusing the
wrong pipeline turns one stripe black. Each dependent lookup is followed
by two black draws. One must fail the alpha test and the other must fail
the depth test after DOT_ZW replaces its depth. Each group of 60 frames
issues 240 draws. The stripes use different source registers in the last
vertex instruction. The 48-instruction version needs distinct pipelines.
The 49-instruction version uses one interpreter for both. The number of descriptor allocations
depends on the queue limit and how often images retire.

#### M4.5 Review and evidence

The initial M4 Windows release build ran on a GeForce RTX 5070 Ti. The GL log
confirmed threaded optimisation at startup. Linux i386 ran under Xvfb in
a Debian guest with Mesa llvmpipe. Both showed a menu and a Blood Gulch
scene with first-person geometry, text and HUD. Both ran the dedicated
server with the GPU driver unavailable. Windows also exercised three
resizes, Blood Gulch to Beaver Creek and back, Blood Gulch to Custom
Edition Snowcast and back, and the opening of Two Betrayals at 1280 by
720. A missing Custom Edition map returned to the menu with an error
dialog and a subsequent Blood Gulch load succeeded.

A separate missing Xbox map test entered the failed-load loop. Sending
another map command through the test console crashed both builds in
`hs_tokenize` via `datum_new`. Keep that engine issue separate from the
renderer. The Linux guest showed a long software-driver stall. Physical
Linux GPU pacing, fullscreen changes and display loss remain open.

The initial Windows comparison by present number differed by 28,763
pixels even between two OpenGL runs. With the controls in M4.1, both
renderers reproduced their own images exactly on both systems. The two
logged seeds matched across all four runs of each scene on each system.
Each image has 307,200 pixels. The columns count pixels with any change,
pixels with a change greater than four and the largest absolute channel
change on an eight-bit scale. The two scenes gave the same loading results.

| Sample | Windows changed | Above 4 | Max | Linux changed | Above 4 | Max |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Loading 1 | 0 | 0 | 0 | 968 | 0 | 1 |
| Loading 2 | 0 | 0 | 0 | 1,556 | 0 | 3 |
| Menu 60 | 900 | 0 | 3 | 29,108 | 0 | 4 |
| Menu 100 | 886 | 0 | 3 | 28,445 | 0 | 4 |
| Menu 140 | 896 | 0 | 3 | 28,399 | 0 | 3 |
| Blood Gulch 60 | 3,073 | 22 | 156 | 52,555 | 20 | 15 |
| Blood Gulch 100 | 2,901 | 23 | 29 | 52,180 | 20 | 15 |
| Blood Gulch 140 | 2,977 | 23 | 44 | 52,548 | 19 | 15 |

Before correcting the mask border, the two Windows loading images differed
at 196,320 and 200,160 pixels. Both now match. At Blood Gulch tick 60 the
largest Windows difference is at (372, 335) on the weapon edge. Separate
builds with stricter vertex arithmetic and with shader optimisation gave
the same error counts and maxima.

In a separate Windows diagnostic, the fragment shaders wrote an encoding
of reciprocal W and window depth to RGB, keeping the game's blending.
At (372, 335) the diagnostic showed the same one-pixel shift in the weapon
silhouette. Only two pixels per tick differed by more than four levels in
both the encoded W channel and the original colour. Nineteen colour outliers
stayed at the same coordinates across all three ticks. Investigate coverage
at the moving edge separately from interpolation and texture sampling on
the static scenery. The diagnostic cannot establish the cause of either.

The offscreen suite matched all RGBA bytes in 229 draws. The presentation
test passed 480 frames on Windows (limits 1, 3, 8 and 0) and 120 on Linux
(limit 3). Omitting the feedback copy from a test build failed the pixel
check. The X11 driver reported the same extent after some resize requests.
Checking that extent stopped repeated recreation of an identical swapchain.

In M4.5, during frames 61 to 120 on Windows Blood Gulch, Vulkan issued 4,440
draws with 3,420 descriptor sets and 2,220 pipeline binds. OpenGL
reported 440 KiB mirrored and 17 KiB streamed. Vulkan reported 3,302 KiB
streamed, including the expanded vertex registers. These counters exclude
texture uploads and do not establish a frame rate.

The branch review against AGENTS.md and CODINGSTANDARDS.md covered the
shared callers, Vulkan device and shaders, build scripts, tests and notes.
It corrected the accounting for immediate draws, clears and streamed bytes,
feedback lifetime on reset and the comparison's handling of blank frames.
The capture changes stay in private builds. The default Windows OpenGL
build and the Android and web builds linked. Mobile and browser gameplay
were not exercised.

#### M4.6 Desktop geometry, sampling and frame pacing

The live device now binds the game's aligned vertex declarations directly.
The layout, including each stream stride and register format, belongs to
the pipeline key. Unwritten registers use a zero-stride binding. The
shader recovers packed 11/11/10 normals from four bytes and swizzles Xbox
colours. A negative base vertex keeps the original indices when uploading
only the referenced range. The fallback still expands unsupported or
unaligned declarations and primitives that need new indices. Immediate
draws pack only position and the registers written since Begin.

Each fenced slot reserves 5 MiB of its mapped stream for reusable geometry
and keeps a CPU copy of those bytes. The address and length select up to
eight candidate ranges. After a range of at least 4 KiB repeats, the
device asks the desktop memory watch to protect it. An unchanged generation
can reuse the same address and length only if every page is still watched.
The same check enables the existing index bounds cache. A write, remap,
failed protection or unwatched page forces a byte comparison for geometry
and a fresh bounds scan for unwatched indices.
The first version tried one candidate. Two Linux runs streamed 16 and
145 KiB per frame because unrelated ranges could evict one another.
The device can replace a range from an earlier recording after its fence
signals. A second write during recording must use different storage.
When a new range cannot fit, it uses ordinary streaming. After the
fence signals, keep the ranges used in that recording. Place each new
range in the smallest span of free 4 KiB pages that fits. This leaves
room for large meshes without uploading the entire cache on overflow.
The earlier 4 MiB limit was smaller than the geometry used in one
frame on the Standard route with MSAA. The extra MiB per slot costs
6 MiB for three slots including their CPU copies.
If the CPU copy cannot be allocated, draws use ordinary streaming.
These entries hold bytes only. A changed map, buffer, declaration or
index range cannot inherit the previous drawing state.

Descriptor sets also belong to the fenced slot. The key includes the
uniform buffer, views and samplers. Changing a uniform offset leaves the
set reusable. Before destroying retired views, invalidate the lookups
in every slot so a recycled handle cannot find an old set. Reset a full
pool only after its own fence signals. In the second 60-frame Blood Gulch
interval, 4,440 draws needed no new sets on either system. Pipeline binds
rose from 2,220 to 2,820 because different shader programs now select
different pipelines.

The Vulkan pipeline specialises the four texture stages and up to eight
register combiners. The key includes the instruction words from the
texture modes through the last active combiner. Colours and transforms
still come from the uniform block. This removes per-pixel instruction
decoding for constant fields and leaves the driver to eliminate unused
stages. Compiling the variants on first use can cause a long frame.
The key also distinguishes the alpha test, HUD channel operations and
which stages need a custom border colour. Only programs using DOT_ZW
select the variant that writes fragment depth. This lets the driver reject
occluded fragments early where possible.

Vertex programs of up to 48 instructions use the same technique. Longer
programs use the same instruction handler in a loop. The interpreter
reads the instructions and length from the draw's uniform block. Changing
an instruction therefore needs a new pipeline only in the short path.
The adapter caches translations by instruction count and exact input words.
Only the interpreter needs instruction words in the uniform buffer.
The pipeline and sampler
lookups hash common fields and compare the full keys on a hit. Record
dynamic state on the first draw of each command buffer and on changes.

In an instrumented Windows run, the average time inside queue presentation
was about 0.8 ms per frame. Specialising the pixel shader reduced it to
about 0.35 ms. M4 allowed one submission and presentation to overlap
preparation of the next frame. The game thread resolves resources and
copies draw parameters into the current slot. The slot holds up to 4,096
commands, including uploads and shadow face copies. Only one thread uses a
command pool at a time. See [M6](#command-recording-and-texture-cleanup)
for the current recording and presentation order. A single
frame in flight, a screenshot, VSync or an unavailable worker uses the
synchronous path. The single-frame test caught a crash on destroying
unallocated semaphores. Only allocated handles are now destroyed.

The OpenGL pixel shader scales a linear texture's final sample position
by the reciprocal dimensions. Vulkan used to scale the incoming coordinate
before projection or the offset. A dependent read could then miss the
scale entirely. The live test samples a two-texel white and black mask at
0.75 texels through the previous stage's alpha and red. The previous
shader returns black and fails the feedback check. The indexed case
reuses both versions of a modified range before submitting either draw
to the queue. The test verifies the result after submission. Like OpenGL,
Vulkan keeps a higher anisotropy level requested by the game, subject to
the device limit. The display preference can raise it for eligible maps.

For a separate CPU frame-interval measurement, use the two private M4.1
executables and another empty output path. On Windows run this command.

```sh
python port/tools/vulkan/check_game.py --pacing build/vulkan/windows-gl-capture/OpenCE.exe build/vulkan/windows-vk-capture/OpenCE.exe assets/maps build/m46-pacing
```

The test runs each renderer twice in a hidden window with the same
offline settings and fixed simulation steps. It disables the FPS cap,
VSync, screenshot readback and the requested validation layers. It reverses
the renderer order for the second pair. Starting at tick 60 it times 300
consecutive intervals between entries to Present
with the monotonic clock. It logs the samples after the final interval.
Use `--long-pacing` instead of `--pacing` for 6,000 intervals on fast
devices. The Windows results below use the longer test. The Linux guest
uses 300 intervals to stay within the automated run's time limit.
FPS is total frames divided by elapsed time. The percentiles use nearest
rank. These are application intervals at 640 by 480, including queue
waits. They cannot establish scanout timing or sustained combat performance.

These runs preceded the final sampling fixes.

| System | Renderer | FPS, runs 1 and 2 | 95th percentile (ms) | 99th percentile (ms) |
| --- | --- | ---: | ---: | ---: |
| Windows, RTX 5070 Ti | OpenGL | 2253.9 / 2222.5 | 0.663 / 0.695 | 0.802 / 0.941 |
| Windows, RTX 5070 Ti | Vulkan | 2748.3 / 2724.5 | 0.506 / 0.510 | 0.655 / 0.611 |
| Linux i386, llvmpipe | OpenGL | 37.9 / 37.9 | 29.262 / 30.682 | 37.300 / 41.691 |
| Linux i386, llvmpipe | Vulkan | 34.6 / 34.4 | 32.696 / 32.257 | 36.871 / 37.922 |

Windows ran OpenCE.exe with NVIDIA threaded optimisation confirmed in
the OpenGL logs. Linux ran under Xvfb in a disconnected Debian guest.
The Linux timings include software rendering and are sensitive to host
load. The Linux suite overlapped a Windows build. A repeat with the
Linux guest running alone measured 39.5 and 39.5 FPS on OpenGL and
35.9 and 34.8 FPS on Vulkan. The Windows timing runs started after
the build and Linux suite had finished.
In both repeats on both systems, frames 61 to 120 of Blood Gulch
averaged 471 to 472 KiB of geometry reused and 8 KiB streamed per frame on
Vulkan. OpenGL reused 440 KiB and streamed 17 KiB. The layouts differ.
With geometry reuse alone Vulkan measured 754.3 and 754.9 FPS on
Windows. With recording on the submission thread, Vulkan exceeded the
OpenGL mean in both Windows runs. The longest Vulkan intervals were
5.159 and 0.980 ms. OpenGL reached 1.237 and 3.934 ms. Linux software
rendering still fell short. These short runs cannot establish a sustained
minimum.

The 229 offscreen draws matched exactly. The live presentation test
passed 480 frames on each platform with validation enabled.
Reverting the sampler calculation in a separate build failed the feedback
image check. Restricting the lookup to one candidate failed the range
reuse check. Omitting the program from the pipeline lookup failed the
two-stripe test. Draining the command list after each command still
passed. Bypassing depth replacement, ignoring the alpha test in the
pipeline key or ignoring write generations each failed the image check
in a private build. No tolerance was added to the game comparisons.

On Windows, changing vertex multiply-add instructions, requesting finer
texture gradients or removing fragment depth writes did not fix the
weapon edge. Accumulating vertex dot products from X with fused operations
in the live shader removed the error at (372, 335) on tick 60. Both
renderers returned RGB (2, 3, 2). The engine's CPU maths are unchanged.

The crops below show the same weapon edge at 16 times its original size.
In each pair the left half is OpenGL and the right half is Vulkan.

| Before the vertex change | After the vertex change |
| --- | --- |
| ![Weapon edge before](../images/vulkan-weapon-edge-before.png) | ![Weapon edge after](../images/vulkan-weapon-edge-after.png) |

After the vertex change the Windows menu still differed at 850, 828
and 831 pixels and Blood Gulch at 2,132, 2,078 and 2,113. The largest
gameplay channel difference was 15 at (357, 251) on all three ticks.
The coordinates matched. The Vulkan sampler blended across cube faces,
whereas desktop GL filtered within the selected face. Changing just this
sampler flag removed every Blood Gulch difference. The presentation test
now samples near the edge of a white face next to a black face. It failed
with the old filter.

At tick 60 the sample at (357, 251) changed from RGB (71, 58, 39) to
the OpenGL value (86, 68, 45). Each crop shows OpenGL, Vulkan and
the absolute channel differences amplified 16 times, from left to right.

| Before the cube filter change | After the change |
| --- | --- |
| ![Cube edge before](../images/vulkan-cube-filter-before.png) | ![Cube edge after](../images/vulkan-cube-filter-after.png) |

Two menu pixels still differed by one level. Rounding the vertex
multiply-add once for the diffuse and specular outputs removed those
differences. Applying it to temporary registers too changed the weapon
geometry, so position calculations retain their previous rounding.
Both Windows repeats matched exactly across renderers on all four loading
frames and six menu and gameplay captures.

On Linux the cube filter alone left 1,193 menu pixels and 2,132 Blood
Gulch pixels different at tick 60. Selecting the last vertex as in GL
matched the loading frames and reduced those counts to 266 and 181.
The remaining errors appeared in the samples before the register
combiners. A direct lookup without projection matched the menu.

The vertex decoder tracks which texture coordinates retain the initial
W of one. For Mesa llvmpipe only, the fragment pipeline uses one directly
in the projection for those coordinates. Interpolating the constant and
then dividing by it changed the colour by up to two levels. Applying
the same shortcut on the GeForce introduced 921 different Blood Gulch
pixels at tick 60, so other drivers keep the interpolated divisor.
Fixed-function draws and programs that write W retain projection.
Both Linux repeats matched exactly on all ten comparisons. The decoder
test checks the masks for all four coordinates, including a partial
write after a W write.

Run the same two capture executables with `--transitions` and a fresh
output directory to check map changes. The test restarts Blood Gulch,
returns to the menu, requests a missing Custom Edition map and checks
the refusal in the game's log. It then reloads Blood Gulch, returns to
the menu and quits. Both renderers completed that sequence on Windows
and Linux.

A longer Windows run exposed two calls into GL without a context.
Unloading the menu deleted its artwork through GL. Loading an MCC map
created textures through GL. Both now use the selected renderer's
texture functions. The desktop GL path still allocates the mip chain
before upload and sets the channel order. Vulkan allocates it on the
first upload. The Windows Vulkan run also went from Blood Gulch to
Snowcast (Custom Edition) and back, then to Bigass Tropical (MCC) and
back in the same process. Each map reached tick 65 and the game
returned to the menu without a validation error. This checks texture
lifetime. The additional maps have no image comparison in this test.

Custom Edition also assigns different channel orders to multipurpose
textures and HUD meters. The Vulkan upload used to ignore those orders.
The image view now uses the same channel table as GL. When the order
changes, the previous image stays alive until the frame fence signals.
In the presentation test, two texels hold opposite masks in RGB and
alpha. The test reads alpha first, then reuses the name for two BC2
uploads. Only the second upload has the expected RGB mask. Ignoring
the channel order failed the first image comparison.

Both desktop builds also started a dedicated server on loopback with
the dummy video driver and no shaders in the game directory. On Windows
and Linux the status file reported a lobby, `sv_status` listed the
rotation and `quit` exited successfully without opening a renderer.

The following runs include the sampling fixes. Selecting the last
vertex on the GeForce as well as llvmpipe produced only 2,135.6 and
2,215.1 FPS on Vulkan against 2,410.1 and 2,378.8 on OpenGL. The GeForce
matched without that change. Only llvmpipe requests the last vertex.

| System | Renderer | FPS, runs 1 and 2 | 95th percentile (ms) | 99th percentile (ms) |
| --- | --- | ---: | ---: | ---: |
| Windows, RTX 5070 Ti | OpenGL | 2358.4 / 2338.3 | 0.639 / 0.636 | 0.799 / 0.776 |
| Windows, RTX 5070 Ti | Vulkan | 2720.4 / 2702.4 | 0.528 / 0.504 | 0.667 / 0.610 |
| Linux i386, llvmpipe | OpenGL | 38.2 / 38.8 | 29.608 / 27.999 | 34.493 / 31.336 |
| Linux i386, llvmpipe | Vulkan | 37.0 / 35.9 | 28.907 / 29.423 | 35.705 / 31.633 |

Sampling compressed textures accounted for the remaining deficit on
llvmpipe. Decoding on the CPU improved throughput but changed pixels.
Instead, on llvmpipe only, the driver now blits each mip level once
after upload. This keeps the driver's conversion and rounding. The
renderer limits this to 2D BC1, BC2 and BC3 images of up to 1,048,576
base texels when both formats support the blit. Decoded texels across
all levels have a 32 MiB budget, including images awaiting a fence.
Other textures and hardware drivers keep the compressed images.

With the guest pinned to the same eight host cores for both renderers,
two runs of 300 intervals in GL, Vulkan, Vulkan, GL order gave the
following results. The guest used six virtual CPUs and three llvmpipe
workers. These are software rendering results.

| Linux i386 | FPS, runs 1 and 2 | 95th percentile (ms) | 99th percentile (ms) |
| --- | ---: | ---: | ---: |
| OpenGL | 38.9 / 39.1 | 27.004 / 27.188 | 29.157 / 28.649 |
| Vulkan | 45.7 / 44.2 | 22.945 / 24.602 | 24.546 / 27.655 |

With a 240 FPS cap, 300 Windows application intervals averaged 239.99
FPS on GL and 240.02 on Vulkan. With VSync enabled the hidden window
used the unfocused frame limiter at 359.97 and 359.72 FPS respectively.
In this case the Vulkan swapchain used immediate presentation.

Windows timings varied in later runs. The same Vulkan executable reached
2,397.6 and 2,366.9 FPS against 2,163.2 and 2,261.0 on GL. Its 99th
percentiles were worse at 1.744 and 1.642 ms against 0.859 and 0.822 ms.
A separate instrumented build measured 2,293.4 and 2,660.6 FPS with the
presentation thread and 1,184.5 and 1,182.7 on the synchronous path.
The synchronous path spent about 0.4 ms per frame waiting on the fence.
The slower 99th percentiles did not recur in the threaded diagnostic runs.

A separate 210-frame test under Xvfb with JWM checked pixels from the
X11 window after presentation. The two stripe colours and black borders
matched at all seven checkpoints, including 1024 by 768 fullscreen,
return to windowed mode and an unscaled 32 by 32 window. The window
also minimised and restored. This checks composition on a virtual display.

On Windows, a separate noninteractive desktop hosted the entire test
process. Over 180 frames the test minimised and restored the window,
entered 2560 by 1440 borderless fullscreen and returned to a 640 by
360 window. The six feedback images matched, the window flags changed
as expected and Vulkan validation reported no errors. This checks the
swapchain and its input, without measuring physical scanout.

The M4.6 review against AGENTS.md and CODINGSTANDARDS.md covered the
branch relative to testing, including new files, build tools, fixtures
and documentation. The review corrected the range lookup and shutdown
issues described above. The existing memory watch reports a generation
even when a page is writable. Vulkan needs to distinguish a successful
watch from a failed or partial one before trusting cached bytes. A separate
desktop query checks every page and compiles only for Vulkan. The
original callers retain their existing query. Windows tests covered a
partial watch, a write to the second page, a host write, a remap and
failed protection. Android and web builds linked after the shared
header change. OpenGL remains the default. No game,
tag, map format or network code changed.

**Scope of the M4 checks.** Physical scanout, display loss and a
hardware Linux driver remain untested. The live Vulkan path renders
single-sample SDR with a vertex interpreter for longer programs. Shader
warm-up and batching still need comparison in heavy scenes. Later
milestones cover the remaining effects, dynamic lighting and Modern
shadows. The twelve M0 performance targets remain unchanged and
unmeasured on this build.

### M5 Render targets and Classic effects

The desktop device keeps the game's render order. A texture lookup checks
the selected Classic shadow slot and scale before ordinary colour surfaces.
A draw that samples its own output snapshots the previous pixels once, even
if two stages read them. The copy belongs to the target and retires with it.
The water renderer writes successive mip levels to separate surfaces.
Vulkan copies the levels from the first changed generation and builds only
the missing tail. Repeated draws reuse the assembled texture.

The presentation test draws two stripes and samples the active colour
target. The previous implementation substituted white. The test checks
every pixel, including the boundary between stripes.

| Before | After |
| --- | --- |
| ![White fallback](../images/vulkan-feedback-before.png) | ![Blue and red stripes](../images/vulkan-feedback-after.png) |

Classic shadows use the desktop GL filter's black border, optional reduction
and two separable passes. The filter writes RGB and preserves destination
alpha. One scratch image per scale serves all slots. With the desktop
presentation test built, run it with `--shadows` from its staging directory,
then run `python port/tools/vulkan/check_shadows.py <staging-directory>`
from the checkout with ModernGL installed. This compiles the actual desktop
GL filter and compares every channel of the three RGB captures. The native
test checks alpha separately.

Flare tests count passing samples across all draws in each test. A batch
records the slot, test number and target scale. At presentation, Vulkan
checks older submissions in order and publishes only completed results.
While the device is busy the game retains the last known count. If a query
pool fills within a test, discard the partial result. No flare waits for
the GPU to finish the current frame.

#### Rounding and coverage

The first different pass helps separate sampling differences from missing
geometry. On the GeForce, signed texture components and the order of the
multiply-adds changed which cube texel the water sampled. On llvmpipe,
rounding the mip bias and wrapping negative coordinates before filtering
changed samples. Preserve the GL order of operations and the side of a
subtexel tie on the affected sampler axes.

On Mesa 25.0.7, the same projected vertices produced different coverage
when a horizontal edge crossed pixel centres. GL included the bottom edge
and Vulkan included the top. This moved one row of a motion sensor blip
and put three model pixels over the sky. The first correction moved the
endpoints of selected edges in Vulkan. With MSAA, moving those endpoints
also changed interpolation in neighbouring pixels. See M8 for the
replacement.

#### Comparing the effects

Run `python port/tools/vulkan/build_capture.py --effects` once after
configuring each renderer. Use separate output directories for each run.
The Windows command from the checkout is

```sh
python port/tools/vulkan/check_game.py --effects build/vulkan/windows-gl-effects/OpenCE.exe build/vulkan/windows-vk-effects/OpenCE.exe <maps> <output>
```

On Linux use `build/vulkan/linux-gl-effects/opence` and
`build/vulkan/linux-vk-effects/opence`. Supply the local Xbox UI, Blood
Gulch, Beaver Creek, Chill Out, Derelict (`carousel`), Sidewinder,
`a30`, `b30` and `c40` caches. Keep the output local.

The private builds record 16 RGBA images per view on tick 100, including
the secondary view on Two Betrayals and every split on Blood Gulch.
Particle submission queues sprites for the later transparency pass. A
second Chill Out run aims down and fires, checks sprite submission and
visible impact decals, and supplies a known flash to the window on tick
100. The test changes only temporary source copies. It compares two runs
per renderer, the two random streams, the pass images, final RGB at ticks
60, 100 and 140 and each visibility slot's history. Slot numbers depend
on process addresses, so compare the histories with their multiplicities.
These builds read back intermediate surfaces and cannot measure frame time.

All 12 cases matched in two runs per renderer on Windows with a GeForce
RTX 5070 Ti and on Linux i386 with Mesa llvmpipe 25.0.7. Each sweep
compared 304 intermediate RGBA images, 36 final RGB images and 60
visibility histories. Two Betrayals contributed 32 of the images and
40 histories. The Windows firing case submitted 353 particle sprites.
The regular menu and Blood Gulch comparison matched all ten images on
both systems. Both renderers restarted Blood Gulch, recovered from a
refused map and returned to the menu. The Classic shadow test matched
OpenGL at scales 2, 4 and 8.

Windows ran OpenCE.exe with threaded optimisation confirmed for OpenGL.
Linux ran under Xvfb in an offline guest with software rendering. These
are Classic effects checks at 640 by 480. The twelve M0 performance
targets remain separate.

#### Classic frame times

Use the regular capture builds and `check_game.py --long-pacing` for
uncapped Blood Gulch on Windows. Two pairs in each order gave four runs
of 6,000 gameplay intervals per renderer. The table uses the number of
frames divided by elapsed time, including the longest frame. The samples
measure the game loop with VSync off. They cannot measure display latency.

| Windows | FPS by run | Overall FPS | p99 ms | Longest ms | Time below 240 FPS |
| --- | --- | ---: | ---: | ---: | ---: |
| OpenGL | 2420, 2535, 2393, 2551 | 2473 | 0.681 | 7.743 | 7.743 ms |
| Vulkan | 2817, 2842, 2862, 2875 | 2849 | 0.581 | 1.368 | 0 ms |

With a 240 FPS limit, 300 intervals averaged 239.97 FPS on GL and
240.01 on Vulkan. The capped p99 was 4.375 ms on GL and 4.519 ms on
Vulkan. Requesting VSync in the hidden window exercised the unfocused
limiter and immediate presentation on Vulkan.

On Linux the same offline guest used a fixed set of host cores for
two 300-interval runs per renderer. GL averaged 39.9 and 39.8 FPS,
Vulkan 42.8 and 41.2. The p99 was 25.969 and 25.941 ms on GL, 24.476
and 25.103 ms on Vulkan. Vulkan had the longest single interval at
40.513 ms against 37.860 on GL. Both held the 30 FPS cap on average.

### M6 Dynamic lighting and local Hard shadows

The game's light selection, collision fields, caster lists and face cache
are shared with OpenGL. The desktop Vulkan build uploads the two selected
model volumes once per view and passes the light slots to the Xbox vertex
program or to the per-pixel lighting calculation. For vertex lighting,
round each colour multiply-add once. Changing every multiply-add also
changes position and normal transforms.

In a map with modern shadows, keep the same per-pixel model pipeline
when a light drops out. Use the draw's mask to skip its depth reads
and select the original unshadowed lighting arithmetic. In a Windows
Two Betrayals trace, splitting these pipelines compiled two more
variants during combat (134 and 133 ms). Combining the keys reduced
144 pipelines to 134 and removed both misses.

Two further stalls (142 and 90 ms) came from the first additive and
multiply impact decals. When the first decal appears, prepare the other
blend functions on at most two workers. Keep the original draw order and
require a full key match before using a pipeline. Reclaim completed
workers before preparing another group, on use or at shutdown. If both
workers are busy or preparation fails, compile on the drawing thread
when needed.

To check the limit in a private presentation build, hold the compiler
threads at a semaphore before creating pipelines. Request the three
blends for four distinct sets of combiner inputs, then count the
outstanding thread handles in the pipeline table. Release the workers,
wait for completion without drawing the results and repeat with four
new inputs. The original code held 12 handles after the first group.
The bounded version held two after each group.

To test a cold compile without deleting the driver's cache, use a
private fragment shader with a discard guarded by an impossible lighting
mode. Change the unused value between runs. Log pipeline creation times,
the first draw of each prepared decal and the switch to real time.
On Windows the two compiles took 91 and 90 ms during setup. The first
draws waited 0.015 and 0.007 ms. The longest creation during play was
0.324 ms. This checks the timing of compilation on this route. It does
not establish that every map first draws a decal during setup.

Each local light owns a reversed-depth cube. When the weapon and hands
need a different set of casters, copy the shared depth into a separate
view cube before adding the hidden body to the world. The shared cache
chooses between restoring dirty regions, copying full faces and redrawing.
The device keeps immutable mesh buffers until the last frame using them
retires. An unavailable depth cube leaves the existing lighting in place.

A light that needs its first view cube can take one from a slot whose
view is unused in this window. Keep the world cube and the active view
cubes in place. Invalidate both slots' saved view coverage. Rebuild the
new view before sampling it. Track copies by face so a second write to
the same face waits even when there was no intervening receiver.
In a short moving firefight trace this reduced the number of cubes from
16 to 10. At tick 735 allocating a 2048 cube took 3.9 ms. Reusing one
reduced the longest frame at that tick from 7.7 to 4.6 ms.

Vehicle lighting also uses directional projections. The model receives
up to two depth maps. Ground shadows reuse one scene depth copy per view
and the game's stencil mask. OpenGL's receiver returned an integer from
a floating-point function on an out-of-bounds sample. Mesa rejected the
shader and skipped these passes. Returning a floating-point zero restores
the intended comparison. The game also enables polygon offset for both
lines and filled polygons. Clear both settings before drawing shadows.
Leaving the line setting on biased filled casters on Mesa llvmpipe.

Calculate the receiver slope before rejecting fragments outside the
projection. A neighbouring fragment can fall outside even when the
receiver is inside. Taking derivatives after that return gave undefined
values at the boundary. On Windows the two-player vehicle test found
different visibility there even with identical depth maps. Both renderers
now compute the slope before the return. Fixtures, sun tiles, the
flashlight and the Soft filters belong to M7.

Each frame slot keeps its descriptor sets. When the first pool fills,
append another pool if needed. Keep the full pool first so the next
use of that slot detects exhaustion even after a draw used the second
pool. Once the slot's fence signals, clear the lookup table and reuse
the sets, rewriting every binding before drawing. Putting the newest
pool first let partly filled pools hide all the full ones behind them.

#### Comparing local lighting

Use the two private `--effects` builds described above. Run the following
from the checkout with local Xbox copies of the UI, Blood Gulch, Chill Out
and Two Betrayals. On Linux substitute the two Linux executables.

```sh
python port/tools/vulkan/check_game.py --lighting build/vulkan/windows-gl-effects/OpenCE.exe build/vulkan/windows-vk-effects/OpenCE.exe <maps> <output>
```

The Chill Out firing sequence must produce distinct object passes with
vertex lighting, per-pixel lighting and local Hard shadows. The second
Hard run invalidates the saved faces before each light, leaving the
selected casters and receiver exclusions in place. The normal run must
draw fewer faces. Compare both with the same checks as the Classic runs,
including the secondary view and visibility results on Two Betrayals.
The private builds also enable active camouflage during firing and
place the camera near a vehicle on Blood Gulch in separate Hard runs.
The two-player vehicle run must allocate separate first-person depth
cubes so the hidden player model cannot shadow the weapon and hands.
In the private capture build, advance plasma occlusion fades by elapsed
game ticks. Otherwise a screenshot or a slower draw can change the fade
before the next frame. Keep the real clock in performance runs.

On Windows (RTX 5070 Ti) and Linux (Mesa llvmpipe), all seven scenes
matched within each platform across both runs of both renderers. The
comparisons covered 144 RGBA passes, 21 final RGB frames and 48 visibility
histories per platform. In the Chill Out Hard run, Vulkan drew 1,044
of 3,090 world faces and OpenGL drew 1,041. Both matched the full redraw.
In the two-player vehicle run both used 107 separate view cubes. That
scene redrew all its world faces even with reuse enabled.

Run the presentation test with `--local` to check the depth passes without
maps. On a 16 by 16 face the opaque square covers 256 samples, its cutout
covers 128 and half camouflage leaves 64. Copying half the world face
into a cleared view must leave exactly 128 samples visible there and
none visible behind the original square. Sampling the copied face on a
white plane must darken exactly its left half. The test retires the
meshes and cubes before submitting their last draws.

| Without the receiver | With the receiver |
| --- | --- |
| ![White plane](../images/vulkan-view-shadow-before.png) | ![Shadow on the left half](../images/vulkan-view-shadow-after.png) |

To exercise pool overflow without thousands of textures, build the
[presentation test](../../port/tools/vulkan/present_test.c) with a
temporary copy of `vulkan.c` using four sets per pool. Run with one,
three and eight frame slots under synchronisation validation. Check the
images and query results as usual. The second 60-frame interval repeats
the workload with the same slots and should allocate no new sets. With
eight slots, restoring the old pool order allocated 28 extra sets in
that interval. All three slot counts allocated zero with the correction.

In separate instrumented runs of the moving Two Betrayals combat minute,
count calls to `vkAllocateDescriptorSets` and pools visited when a slot
fills. The old path allocated 461,422 sets and visited up to 74 pools
in a slot. Reusing sets brought those counts down to 34 and two.
The counts exclude setup. Time the game without these counters.

#### Command recording and texture cleanup

The game fills a command list in draw order. A worker records batches
of 256 commands while the game prepares the next draws. Allow one
outstanding batch per frame slot. Wait on that slot before a direct
command, list reuse, submission or shutdown. The presentation thread
waits for the last batch and records any remainder in order. This lets
the game start the next frame without waiting for that batch. A single frame
slot keeps the work on the game thread. If worker creation fails, the
remaining threads can still record all the commands.

Without V-sync the presentation worker acquires the swapchain image,
records the final blit, submits and presents in order. Each slot keeps
the source image alive. Before reusing a slot, wait for the worker to
finish with it and for the GPU fence. Never queue more frames than the
configured slots allow. Finish outstanding work before rebuilding the
swapchain, capturing a frame, presenting synchronously or shutting down.
Schedule older visibility results after the swap and frame limiter, as
OpenGL does. Polling before the swap delayed some counts by one frame in
the two-player vehicle run and changed the picture on Two Betrayals at
tick 140. If the presentation worker is still processing an older frame,
let simulation run before waiting for that submission. Finish the read
at the next target binding, query, result lookup or back buffer handoff,
whichever comes first. Only the game thread writes the result arrays.

Keep the last result while the GPU fence is unsignalled. When a slot
returns to the game, detach its completed batches before the fence can
be reused. Never publish the tests from the current swap.

Combine adjacent image barriers only for distinct images. Select the
stages from the old and new layouts, including vertex reads of the
lighting volumes. Keep the acquired image's transition after the wait
on the transfer stage. Never combine two transitions of the same image.

In the moving firefight the texture cache retired 94 images together.
Freeing them at one fence took the frame to 17.7 and 18.6 ms in two
runs. Invalidate the descriptor lookups at the fence, then free one
unused image per frame. Free the excess immediately above 128 images
or 32 MiB. Decoded images retain their own budget. Drain the list on
allocation failure before retrying, and at shutdown. The longest frame
around that sweep in the cold compile test was 5.84 ms.

Prefer coherent, mapped device memory for the reused geometry and
caster buffers. Fall back to coherent host memory. Leave transient
draw constants on the host. In four short Windows runs per placement,
the mean GPU time per frame fell from 1.99–2.08 ms to 1.92–1.96 ms.
Putting all uploads there instead added about 0.4 ms of CPU work.

#### Windows scheduling

On Windows the Vulkan game and command recording threads request
[High QoS](https://learn.microsoft.com/en-us/windows/win32/procthread/quality-of-service)
when the process uses automatic scheduling. Windows chooses the cores.
The request leaves affinity, priority, the power plan and the NVIDIA
OpenGL profile alone. At device shutdown the game thread returns to
automatic scheduling and the worker exits. Leave scheduling alone if the
process has an explicit execution speed policy or Windows cannot report it.
The 32-bit build cannot reliably read a separate thread override.

In a private build on an i7-14700K, alternating the request during a
single moving firefight gave 273.1 FPS under automatic scheduling and
340.6 FPS with the request. The game thread ended 8,853 of 23,612
frames on efficiency cores under automatic scheduling and 82 of 31,856
with the request. These intervals cover different parts of combat.
Use separate full runs to compare renderers.

Check the state with a 64-bit test launcher. On the test machine the
32-bit process could set thread power throttling but reading it returned
`ERROR_INVALID_PARAMETER`. Read the draw thread before device creation,
after the local shadow test and after device shutdown. Under automatic
process scheduling expect automatic, High QoS, then automatic again.
With explicit High QoS or EcoQoS on the test process, expect no thread
override at any point.

#### Windows local lighting timings

Run the [M0 moving Two Betrayals route](opengl_m0.md) with both
portable release builds named `OpenCE.exe`. Check that the NVIDIA
OpenGL profile reports threading on at startup. Use the same fixed
setup, then measure ticks 450–5850 in real time with three frame slots.
Use 2560 × 1440, reversed depth, 16× anisotropy, per-pixel dynamic
lighting and Modern Hard at 2048. Disable fixture, sun, distant sun and
flashlight shadows, AA, Bloom, Surface Bloom and dithering. Use 8-bit
colour. This isolates local lighting. The twelve M0 targets still apply
with the original settings.

On the i7-14700K and RTX 5070 Ti, Vulkan ran first in pair 1 and
OpenGL first in pair 2. Rates are FPS. The slowest minute
is the slowest rolling 60 seconds. The last column measures the longest
uninterrupted stretch below 240 FPS.

| Pair | Renderer | Average | Slowest minute | 1% low | 0.1% low | p99 ms | Worst ms | Time below 240 | Longest ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1 | OpenGL | 329.21 | 319.72 | 201.69 | 120.58 | 4.35 | 30.35 | 2.78% | 212.52 |
| 1 | Vulkan | 398.21 | 390.78 | 235.56 | 194.91 | 3.89 | 7.42 | 0.83% | 24.38 |
| 2 | OpenGL | 329.31 | 320.98 | 202.03 | 119.85 | 4.32 | 27.71 | 2.50% | 173.01 |
| 2 | Vulkan | 397.71 | 390.92 | 238.05 | 198.16 | 3.88 | 7.12 | 0.69% | 12.09 |

The camera, unit and projectile counts and firing state agreed at all
901 samples per pair. Light counts differed by one at ten samples in
pair 1, eight in pair 2 and ten between the two OpenGL runs. Each run
averaged 11.30 lights and reached 22. These intervals measure the game
loop before presentation. They do not measure display latency.

Both OpenGL runs included clusters of long frames. An earlier OpenGL
control without any frames over 8 ms averaged 328.94 FPS with 1% and
0.1% lows of 218.81 and 190.34 FPS. Waiting for the previous presentation
before starting simulation gave Vulkan 215.61 and 178.22 FPS in that
pair. In two shorter traces, postponing that wait until the renderer
needed the results cut the median wait on simulation frames from over
0.3 ms to less than 0.01 ms. The table uses the final timing in both
orders.

### M7 environmental shadows and Soft filters

The desktop Vulkan build uses the existing selection of lights, casters,
poses and visible tiles. The game still chooses the mode on map load.
Only OpenGL checks the context vendor for the Radeon fallback. A saved
Soft preference must exercise the selected Vulkan filter. Check the
filter in the capture log before comparing pixels.

Local receivers measure radial depth along each ray. Fast uses five
probes and PCSS uses thirteen. With no blockers the centre tap suffices.
Inside a world face the shader can issue the gathers together. Near a
seam each tap must select its own face. Compute the receiver normal
before skipping an unlit fragment. Use the same combiner checks as
OpenGL to defer the specular lookup until the highlight can contribute.

Fixtures retain static depth separately from the overlays for moving
casters. The flashlight has its own projection and can use an extra
slot. Keep the same 24-bit depth and transform order for the spot
casters and receivers. With Mesa, rounding the projector coordinates
differently changed 9,416 depth texels in one 1,024-square map. Using
the same ordered calculation brought that difference to zero.

Sunlight uses the near, distant, close and contact maps selected for
each view, including the scope focus. With depth clamping, rasterize
the exit faces of the light volume and select the depth test for the
main view's depth direction. Without it, cover the viewport and reject
positions outside the projection in the fragment shader. Changing
sunlight on a model uses the draw constants. Compiling a new pipeline
at the first transition stalled the moving firefight.

#### Repeating the shadow comparisons

Build the two private `--effects` executables as for M6. Run
[check_game.py](../../port/tools/vulkan/check_game.py) with each row's
option, the OpenGL and Vulkan paths, the Xbox maps directory and a new
output directory for each run. Use `OpenCE.exe` on Windows.

| Option | What to compare |
| --- | --- |
| `--lighting` and `--soft fast`, `--soft pcss` | Local shadows without fixtures or sun, active camouflage and vehicle projection. |
| `--spots hard`, `--spots fast`, `--spots pcss` | Fixtures, flashlight alone and both together. Check layer selection and static depth reuse. |
| `--sun hard`, `--sun fast`, `--sun pcss` | Near only, distant coverage, all light families and two players. Vary detail range, tint, contact filtering and the flashlight budget. |
| `--scope hard`, `--scope fast`, `--scope pcss` | Move the camera into and out of a focused view and check the focus distance. |

For each renderer compare normal reuse with forced redraw. Check the
light identities, effective filters, view coverage, visibility histories
and final RGB at ticks 60, 100 and 140. Sun and scope runs also compare
the intermediate passes at ticks 60, 99, 100 and 140. The extra tick
caught a ground detail mismatch that the final frames missed. NVIDIA
OpenGL evaluated the inverted term of that blend as a fused multiply-add
before adding the second product. Rounding the inverted weight first
also changed one blue channel in a scoped sequence.

Run the following with the presentation test and the game's shaders in
the same directory. The scalar test compares a synthetic receiver with
individual ray intersections for a fixed edge, a moved edge, a slope,
contact and an empty face. It checks all 61,440 pixels across the three
filters. The texture test keeps one set of textures live while replacing
its neighbours after frame retirement.

```sh
python port/tools/vulkan/check_local.py <present-executable>
<present-executable> --textures
```

The [Radeon report](renderer_validation.md#radeon-soft-shadows) remains
unverified on physical hardware. The Windows NVIDIA and Linux Mesa
comparisons cannot establish the result on the reported RX 7600.

#### M7 results

On the RTX 5070 Ti the 39 Windows cases matched across 1,600 intermediate
RGBA images, 117 final RGB frames and 97 visibility histories. The
scope and sun tests account for 1,152 of those intermediate images.
The test below uses one synthetic light and an edge halfway across
its depth map. Disabling the blocker search in a temporary build made
the first Fast check fail at (31, 0), returning 0 instead of 66.

| Hard | Fast | PCSS |
| --- | --- | --- |
| ![Hard edge](../images/vulkan-local-hard.png) | ![Fast edge](../images/vulkan-local-fast.png) | ![PCSS edge](../images/vulkan-local-pcss.png) |

In an offline Linux i386 guest under Xvfb, Mesa 26.3.3 with LLVM 22.1.8
matched on 256 intermediate images and 12 final frames. These four cases
covered all three filters with fixtures, flashlight and sun together,
plus Fast with the sun and local lights. The earlier Mesa 25.0.7 OpenGL
reference aborted in LLVM compiling Soft fixture shaders. Neither the
software driver results nor a successful build measure Linux GPU pacing.

Repeat the Windows local lighting timings above with fixtures, flashlight
shadows, sun and distant sun enabled. Use detail range 20, the default
near filter, no tint and no extra flashlight slot. Keep AA, both bloom
options, dithering and HDR off. These are interim lighting comparisons.
All twelve frozen targets retain their original settings.

Each row averages three hidden, offline 180-second runs, rotating mode
order and alternating which renderer ran first. All reached tick 5850.
Rates are FPS, including the slowest rolling minute. Frame times are in
milliseconds. The last column totals frames over 8 ms across the three runs.

| Mode | Renderer | Mean | Slowest minute | 1% low | 0.1% low | p99 | p99.9 | Time below 240 FPS | Over 8 ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Hard | OpenGL | 296.62 | 290.52 | 193.17 | 142.20 | 4.73 | 5.53 | 8.09% | 24 |
| Hard | Vulkan | 343.05 | 336.75 | 207.13 | 171.60 | 4.44 | 5.35 | 3.42% | 4 |
| Fast | OpenGL | 268.85 | 262.85 | 168.82 | 99.89 | 5.15 | 6.84 | 22.33% | 98 |
| Fast | Vulkan | 315.50 | 309.09 | 194.10 | 166.71 | 4.79 | 5.58 | 7.17% | 2 |
| PCSS | OpenGL | 234.77 | 227.96 | 153.81 | 101.63 | 5.80 | 7.06 | 58.50% | 67 |
| PCSS | Vulkan | 268.65 | 261.37 | 169.84 | 146.62 | 5.52 | 6.34 | 27.77% | 6 |

The camera, firing, projectile and unit samples agreed at all 901 points
per pair. Light counts differed by one at 6–11 samples per pair and at
4–13 samples between OpenGL runs. The second Hard pair had a p99.9 of
5.63 ms on Vulkan and 5.52 ms on OpenGL. The other two pairs were
5.18 vs 5.57 and 5.26 vs 5.50 ms. The four Vulkan frames over 8 ms
were all in the second run.

In a short diagnostic replay, 32 of the 50 longest intervals coincided
with the presentation worker starting on an efficiency core. Extending
the existing Windows scheduling request to that worker reduced the
count to two in a repeat. The request leaves explicit process power
settings alone. A 64-bit observer checked all three threads with
automatic scheduling and both explicit settings.

### M8 desktop effects and display settings

OpenGL is still the default build. With `--vulkan`, the game calls the
same three operations in [render.c](../../source/render/render.c) after
the lens flares and before the HUD. Each operation uses the player's
part of the back buffer. A player can see the next player's bright
pixels through a blur if either the input or the scratch image is
sampled outside that rectangle.

1. Bloom downsamples the view, estimates local brightness, extracts
   highlights, then blurs at two scales. The first eligible sand draw
   starts a second colour attachment. Subsequent lightmap draws mark
   sand or cover it. The mask belongs to that view. With Bloom off the
   Surface Bloom selection remains saved and no mask is read.
2. In SDR the composite adds light in the remaining headroom. In HDR
   it feeds the tone mapping pass. Both keep the alpha channel for the
   game. Tone mapping reads the resolved scene before writing the
   original target. The UI is drawn after this pass.
3. FXAA and SMAA read a copy of the view. SMAA clears the edge and
   weight targets before each view and uses the same two lookup tables
   as OpenGL. Supersampling uses the game's resolution selection and
   the final scale to the window. MSAA instead keeps multisampled
   attachments beside the colour, depth and mask images. Resolve colour
   before sampling it. For shadows, read depth and stencil at the same
   sample and project the receiver to the centre of the pixel. Scale
   visibility counts by the actual sample count.

At 2560×1440 on the Windows NVIDIA driver, a two-sample Vulkan
resolve gave one sample a weight of 129/256 in every fifth column.
The render pass resolve gave the same result. Compare the individual
samples before comparing the resolved image. For two samples on this
driver, fetch each value by integer coordinates and give them equal
weight. For 8-bit targets, including the Surface Bloom mask, writing
the column and row indices into the two samples of a 256×256 square
checks all input pairs. NVIDIA OpenGL rounded odd sums down except
at 31, 63, 95, 127, 159, 191 and 223. A 16-bit normalised target
rounded odd sums up. For HDR the OpenGL resolve also rounds to the
nearest half float with ties up. The Vulkan attachment truncated the
same averages. Round before storing, including the range below the
smallest normal half float.

On NVIDIA, when the 16-bit normalised back buffer and window are the
same size, the display shader can average two samples at the pixel
it is drawing. This saves a full image write and read. Keep the
resolved texture available on demand for a screenshot or a later draw.
Use the ordinary path when scaling, letterboxing or reading other
formats. Check the dithered window separately from the screenshot.
Multiplication by the nearest float to 1/65535 rounds 512 of the
65,536 channel values differently from a normalised texture read.
For a channel value `n`, let `h = n / 65536`. This is exact. Adding
`h / 65535` to `h` in one fused operation gave the expected rounding
for every value. The moving PCSS replay caught three differences
of one level in the 10-bit window before this correction.

Check cutouts at partial coverage. The two-sample case can select one
sample at quarter coverage and none one rounding step below it. On
NVIDIA, OpenGL adds the half-pixel offset in the same operation as
multiplying by the reciprocal width. Check the alpha, derivatives and
sample mask before adjusting the shadow filter.

Also check the texture coordinates of the caster. In a Bigass Tropical
east-facing replay a cutout changed one sun depth texel. The caster
positions and source coordinates agreed. The transformed coordinate
at one vertex differed by one float step. After interpolation the
filtered alpha fell on opposite sides of 127/255. NVIDIA OpenGL rounds
the first product, fuses the second and adds the translation last.
Keep the threshold and the filter unchanged.

For the sun, the receiver depth is clamped to the depth range after
projection to the pixel centre. Both backends use the same half-pixel
tolerance when testing a multisampled level surface against itself.

A light inside a closed model can redraw several 2048² faces whenever
the player's body or weapon enters its radius. Check the bounds of
both against the light before discarding a previous visibility result.
Only unchanged, opaque geometry shared by the two views may seal the
light. If the six-face depth test proves it does, both views can use
the world cube while the private casters remain outside the guard
distance. Check moving a weapon back inside, a single uncovered pixel
and a pending query. All three must restore the ordinary draw path.

For Soft shadows, check the overlap between near and distant tiles.
Compare the weights, the blocker counts, the radius and the first
noncentral tap in that order. In the east-facing replay, NVIDIA OpenGL
attenuated the object radius in one fused operation. It rounded the
Fast pattern and the scaled offset separately before adding the centre.
A single float step in the radius changed the bilinear weights on the
detail tile. Check the model shader separately. On the first-person
weapon NVIDIA OpenGL adds the centre in the same operation as scaling
the detail offset. It measures the fade from the centre before adding
the half-tile translation. Compare the lit colour before multiplying
by visibility, since regrouping those products can change a sample.

On llvmpipe with four samples, a horizontal edge can pass through a
sample without touching a pixel centre. Recording the primitive at each
sample showed that the two renderers selected adjacent triangles on
model and water surfaces. For NV2A draws on llvmpipe, OpenGL now uses
the lower-left clip origin and reverses Y and winding as on OpenGL ES.
This keeps the same window coordinates and depth range, but includes
the top edge. Vulkan can use the original vertices without the CPU
scan for horizontal edges or the texture coordinate adjustment.

The Vulkan shader uses the same tone curves as OpenGL. Fold the inverse
gamma with a single-precision denominator. On the NVIDIA driver, match
the fused operations in the GT7 curve before encoding luminance. On
llvmpipe, keep the OpenGL expression order. Test both with and without
Bloom to distinguish the composite from the curve.

Check Neutral at exposure 4 with Stronger Bloom. Compare the largest
channel, its compressed value and the fade to white before checking
the final blend. On NVIDIA, both the subtraction and the addition in
that blend use the same unrounded product. Comparing only the default
exposure missed differences that reached the window at exposure 4.

When checking a one-level difference at the window, keep dithering on
and restart with 8-bit output. This keeps the 16-bit back buffer. In a
moving Two Betrayals replay the same two samples differed before Bloom
at both output depths. The 8-bit conversion hid both differences and
the 10-bit conversion exposed one. Check both samples before averaging.
A later blend can separate two averages that initially rounded alike.

In this case the transparent draw used an inverted weight in the
particle mask and a distance fade in the vertex program. NVIDIA OpenGL
subtracts the weighted product in one operation. The fade can read
the product from a different register than the one it writes. Track
the source lane across intervening writes to other lanes.

This check reads the window before presentation. It cannot establish
whether the brief black blocks reported on a 10-bit display are gone.
The [colour depth setting](../../port/linux/README.md) remains
experimental and defaults to 8.

The display draw handles the window format, letterboxing, scaling and
dithering. A key screenshot records the back buffer at draw resolution
with opaque alpha. Compare the actual window separately. A floating-point
window on an SDR desktop cannot establish physical HDR output.

To check the calibration shader on an SDR desktop that accepts scRGB,
substitute a display white of 2 and headroom of 5 in the capture build
only. The peak square should read 10 (800 nits) and its ring 125
(10,000 nits). Set the peak to 1,000 nits and check that the square
changes to 12.5. With the original values, move down to Paper White.
Check all eight greys, the white square at 2 and its ring at 10.
Schedule the input by game tick so both renderers show the same row.
Restore the real display query for the fallback and hardware tests.

#### Comparing effects

Build the private capture executables as for M7. Run these checks with
the paths to the two executables, the local Xbox maps and a new directory
for each command. Keep the pictures and saved settings private.
For deterministic effects comparisons, use one frame in flight on both
renderers. A delayed visibility count can change a flare for several
frames even when each sample agrees. Compare the complete visibility
histories as well as the images. Check asynchronous readback separately
at the default queue depth and leave the benchmark settings unchanged.

```sh
python port/tools/vulkan/check_game.py --post bloom    GL VK MAPS OUT_BLOOM
python port/tools/vulkan/check_game.py --post settings GL VK MAPS OUT_SETTINGS
python port/tools/vulkan/check_game.py --post transitions GL VK MAPS OUT_TRANSITIONS
python port/tools/vulkan/check_game.py --post aa       GL VK MAPS OUT_AA
python port/tools/vulkan/check_game.py --post filtering GL VK MAPS OUT_FILTERING
python port/tools/vulkan/check_game.py --post colour   GL VK MAPS OUT_COLOUR
python port/tools/vulkan/check_game.py --post menus    GL VK MAPS OUT_MENUS
python port/tools/vulkan/check_game.py --cache         GL VK MAPS OUT_CACHE
```

The filtering test captures the weapon without firing and the edge of the
radar sweep. It then compares each level with OpenGL on a device that
supports 16× anisotropy and checks that changing levels changes the picture.
On the Windows NVIDIA test system, solid colours in successive mip levels
showed different blend weights despite equal sampler settings. Increasing
the texture gradient in eighths of a mip level showed the Vulkan blend
starting earlier. The NVIDIA sampler correction centres the blend as in
OpenGL. It leaves isotropic filtering and point selection of mip levels alone.

In the moving Two Betrayals firefight, compare the three-dimensional
light falloff near each face of the texture. The loading screen can
leave a grey border on that stage. Even with the same coordinates,
derivatives and mip level, adding the border after filtering transparent
black changed the light reflected on the weapon. Use the sampler's
custom colour for 2D textures and volumes when the device supports it
without a format and the custom sampler limit covers the full sampler
budget. Keep the shader calculation available on other devices.

The radar mask uses the same nonzero border alpha as the sweep. At the
edge of the 64-pixel render target, the filter can reach beyond the sampled
mip level even though it would stay inside the original texture. Weight the
border at the dimensions of each sampled level before blending the levels.
Check the blip's red channel after drawing the mask. A change in the
mask's alpha affects the destination through the source alpha blend.
The first-person weapon also exercises the vertex program's distant lights
when neither point light tests for occlusion. Its colour accumulates in
temporary registers before interpolation.

The checks compare random streams, visibility results, intermediate
attachments, three frames, a PNG from the screenshot command and the
window before presentation. Capture the primary view after Bloom,
tone mapping and AA separately. A one-step difference in tone mapping
can disappear during filtering or grow into a different edge in SMAA.
A requested MSAA count that the device
cannot supply is reported separately from a pixel mismatch. The settings
test writes to a private configuration using the menu's settings functions.
It compares the old boolean values and environment overrides with the
corresponding string choices. It switches off Bloom while Surface Bloom
is selected, changes filters and precision, then returns to the original
settings. Each renderer also starts from each saved configuration.

The menu test includes the first two draws that read the loading
screen back. The window format and dithering must be known before the
first draw. The private builds wait for profile enumeration and keep
the Xbox menu shortcut visible so driver startup time cannot advance
its fade. The test compares both menu styles, original and native
resolution, high resolution text, 10-bit colour, dithering and MSAA.

The transition test turns Bloom off on a restart of The Silent
Cartographer, restores it, returns to the menu and tries a missing
Custom Edition map. It then loads Blood Gulch and returns to the menu.
Check that Surface Bloom stays selected, the mask disappears while
Bloom is off and the new level supplies its own mask. Compare the
intermediate images, window output and gameplay pictures across both
renderers.

#### Checking presentation and Bloom

The pictures below use the same synthetic 512 × 288 SDR target.
The grid shows where the light spreads beyond the original bright
edges. Compare with Bloom disabled and at its default strength.

| Bloom off | Bloom on |
| --- | --- |
| ![Unfiltered rings](../images/vulkan-bloom-before.png) | ![Bloom around the rings](../images/vulkan-bloom-after.png) |

The Windows comparisons covered the menus, high resolution HUD,
colour and filter choices, split views, both depth directions, AA,
Bloom, Surface Bloom, settings and level transitions. The calibration
test simulated an HDR display and read the floating-point output.
Physical HDR output still needs a display check. The shader cache
checks included cold, warm, disabled, damaged and incomplete data.

On the RTX 5070 Ti the hidden presentation test ran with one through
four frames in flight, resizing and switching present modes. Its
`--local` test clears 500 shadow faces before the visibility checks to
exercise query reuse. The Linux i386 presentation check used Xvfb
and llvmpipe with three frames in flight. Both ran with synchronisation
validation. The software device cannot measure Linux GPU pacing.

#### Windows firefights and Tropical routes

On the Core i7-14700K and RTX 5070 Ti, the twelve offline comparisons
matched the OpenGL replay and the saved reference on all 348 outputs.
Each case compared five screenshots, 19 intermediate images, four Bloom
images and the 10-bit window. The two random streams and the sampled
camera and combat state also matched. [Check these before timing](renderer_validation.md#before-timing-a-windows-build).

Use the [M0 settings and clock](opengl_m0.md) with three frames in
flight for timing. These runs used 2560 × 1440, 2× MSAA, reversed depth,
dynamic lighting, 2048 shadows, both Bloom options and 10-bit SDR with
dithering. Each renderer ran as OpenCE.exe. OpenGL reported NVIDIA
threading on at startup. Alternate the first renderer in each pair.
Reject interference and unequal workloads. In one discarded pair an
OpenGL stall preceded a sample with five projectiles against four.
Repeat both runs when a workload differs.

Each row averages three 180-second runs per renderer. The paired gain
is the median of the three Vulkan minus OpenGL differences in FPS.
The lows, frame times in milliseconds and time below 240 FPS are for
Vulkan. The [individual runs](vulkan_m8_windows.csv) include both
renderers, the first minute, slowest rolling minute, its start time in
seconds and the longest stretch below 240 FPS.

| Route | Shadows | M0 FPS | GL FPS | Vulkan FPS | Paired gain | 1% low | 0.1% low | p99 | p99.9 | Below 240 |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Tropical Standard | Hard | 334.78 | 324.74 | 353.45 | 28.75 | 239.64 | 217.73 | 4.00 | 4.39 | 0.58% |
| Tropical Standard | Soft Fast | 309.80 | 305.79 | 337.15 | 30.66 | 228.82 | 208.34 | 4.19 | 4.58 | 1.67% |
| Tropical Standard | Soft PCSS | 278.96 | 273.80 | 308.20 | 35.29 | 208.46 | 189.91 | 4.61 | 5.03 | 8.63% |
| Tropical East | Hard | 282.25 | 284.75 | 298.38 | 12.81 | 229.58 | 211.73 | 4.20 | 4.56 | 1.57% |
| Tropical East | Soft Fast | 263.61 | 264.60 | 283.24 | 18.15 | 222.59 | 204.68 | 4.35 | 4.66 | 4.11% |
| Tropical East | Soft PCSS | 228.79 | 232.62 | 254.92 | 22.34 | 202.44 | 185.99 | 4.78 | 5.13 | 23.21% |
| Two Betrayals fixed | Hard | 256.29 | 242.60 | 339.16 | 97.17 | 207.42 | 178.23 | 4.46 | 5.29 | 3.18% |
| Two Betrayals fixed | Soft Fast | 241.71 | 222.48 | 301.04 | 76.80 | 186.45 | 161.98 | 5.01 | 5.80 | 9.88% |
| Two Betrayals fixed | Soft PCSS | 204.04 | 191.32 | 251.24 | 60.12 | 165.43 | 146.40 | 5.71 | 6.46 | 40.65% |
| Two Betrayals moving | Hard | 271.45 | 246.41 | 348.22 | 102.03 | 211.56 | 175.77 | 4.33 | 5.21 | 2.46% |
| Two Betrayals moving | Soft Fast | 239.62 | 229.26 | 321.21 | 91.47 | 192.81 | 164.15 | 4.78 | 5.72 | 6.21% |
| Two Betrayals moving | Soft PCSS | 225.74 | 201.34 | 267.89 | 69.50 | 164.83 | 144.66 | 5.70 | 6.53 | 29.54% |

Standard Hard's p99 was 3.98–4.02 ms against 4.02–4.04 ms in the
paired OpenGL runs. M0 ranged from 3.87 to 4.14 ms. In each of the 18
firefight pairs, both the longest frame and the slowest nine consecutive
frames took less time on Vulkan. OpenGL had 70 frames over 8 ms during
the firefights and Vulkan had 14. These intervals measure the game's
throughput. Check physical presentation, HDR output and input latency
separately.

#### Checking intermittent shadow stalls

In the Windows NVIDIA firefight, consecutive frames could spend over
3 ms drawing local shadow faces. The same work normally took less than
1 ms. Profiling can hide this fault. In a diagnostic build, alternate
timestamp writes inside and outside the passes during a burst, leaving
the draws and clears unchanged. Writing inside the pass brought the
cost back below 1 ms even at the top of the pipeline.

The renderer uses a timestamp inside each shadow pass on this driver.
Each frame slot owns its queries. Reset before rendering, including
when the slot runs out of queries. No results are read. Test without
additional GPU instrumentation. Check the first 40 seconds of the
firefight and several laps of Tropical East for repeated slow frames
at the same camera positions. Short runs can reject a change. They
cannot replace the complete comparisons.

The original burst did not recur in the timed firefights. Shorter
slowdowns occurred at other points. In a separate trace the game
thread took 5–7 ms while local shadows took about 0.6 ms. Restricting
the game, recording and presentation threads to performance cores in a
test build still produced a slowdown. Keep the normal scheduling
request and compare CPU work, waits and GPU pass times separately.

#### Preparing shaders

With `display.shader_cache` enabled, Vulkan saves the driver's pipeline
data under `shader_cache/vulkan-<vendor>-<device>.bin`. The cache is
optional. Its limit is 64 MiB. The loader checks the driver, byte count,
checksum and Vulkan header, including the pipeline cache UUID. A failed
load must still allow the first draw. The cache test uses a private save
directory and compares three gameplay frames across cold, warm, disabled,
damaged, mismatched and truncated cache runs. Loading can finish before
the feedback effect starts, so this check compares gameplay only.

Preparation runs automatically during gameplay map loading. A first
visit scans materials for shader variants while the loading bar is up.
Save the list before play and append newly observed combinations on
unload. A valid list for the map and settings skips the material scan
on later loads. Returning to the menu ends the map's ownership of unused
pipelines. A restart, checkpoint revert or BSP change keeps that ownership
and never starts the loading bar or repeats the scan.
The renderer can infer the packed model layout from the declaration.
It must leave the placeholder bitmap addresses and vertex buffers
alone. Stencil operations can change between a first-person draw and
the world without changing the pipeline. Record them with the masks
and reference value on the command buffer.

Vulkan records up to 1,024 pipelines per map and settings combination
under `shader_cache/vulkan-<name hash>-<variant>.recipes`. The records describe
render states, declarations and shader instructions. Validate the file
and each description before preparing it. At draw time the entire key
and program must match. Two compiler slots are shared with decal
preparation. Join the jobs before releasing unused pipelines. The
cache check verifies that disabling disk storage still prepares shaders,
switching sample counts preserves the original list and an incomplete
list causes a new scan. Losing just the driver cache keeps the list usable.

The Windows transition check uses the same reset request as the pause
menu. It records the start, progress and end of the loading effect. On
Blood Gulch and Two Betrayals with Hard shadows, both renderers opened
one bar on each visit and none on reset or return to the menu. Classic
shadows on Blood Gulch gave the same result. The first Hard visits
selected 166 and 265 materials respectively. Reloading reused 122 and
168 Vulkan pipeline descriptions or 105 and 146 OpenGL pairs without
another material scan. Counts include combinations observed during play
and can change with the scene and settings.

#### Display checks by caller

Use [the settings table](../../port/linux/README.md) for the saved
values, defaults and environment variables. The desktop menu comes from
[port_settings.py](../../tools/port_settings.py). Its generated widgets
are checked against the shipped XML by `tools/test_video_settings.py`
and `tools/test_android_dynamic_lighting.py`. Menu choices that control
several lighting settings also need the individual configuration checks.
The following table describes what to observe. Record the results separately.

| Settings under `display` | Where to check the result |
| --- | --- |
| `fullscreen`, `mode`, `resolution`, `window_size`, `window_scale`, `resolution_scaling` | Check the drawable and back buffer separately at window creation, resize and a mode change. Include letterboxing, the original resolution and the supersampling limit. |
| `vsync`, `max_fps`, `frames_in_flight`, `nvidia_threading`, `nvidia_present` | Check swap interval on focus changes, actual frame intervals, queue depth and the OpenGL profile at startup. Check NVIDIA Auto, DXGI and Driver presentation on Windows. Vulkan must leave the OpenGL profile alone. Verify the Vulkan swapchain directly in windowed and fullscreen modes. |
| `show_fps`, `latency_meter`, `stats_log` | Compare the counter and input indicator in motion. Check that the periodic log names the selected device and map. |
| `interpolation`, `direct_camera`, `fov`, `reticle_scale`, `viewmodel_fov`, `viewmodel_visible`, `passenger_third_person` | Check the moving camera, zoom, reticle, gun and passenger view. Compare against a stationary frame and the same view after dismounting. |
| `anti_aliasing`, `color_depth`, `dithering`, `bloom`, `surface_bloom` | Check view boundaries, masks, sample counts, resolve precision, the display conversion and screenshots before dithering. |
| `hdr`, `hdr_exposure`, `hdr_tone_mapping`, `hdr_output`, `hdr_paper_white`, `hdr_peak_brightness` | Check Video Setup → HDR, including Neutral by default, GT7, ACES and Reinhard. Check exposure from the configuration file. Verify alpha under overlapping decals, bright highlights with Bloom, window selection after restart, calibration patterns, display headroom and SDR fallback. |
| `decal_projection` | Compare Classic level decals, Basic scenery and device collision surfaces and Advanced render meshes including moving vehicles and animated bipeds. Check the legacy setting, unchanged items, unloading and return to Classic. |
| `high_res_hud`, `high_res_text`, `widescreen_loading` | Compare the HUD, scaled menu text, title pictures and loading frames. Check replacements with and without bitmap mods. |
| `menus`, `menu_language`, `menu_cursor`, `map_selection_layout`, `map_thumbnail_style` | Check the PC and Xbox menus, cursor position, map list and vote pictures, including after returning from play. |
| `hud_button_style` and its Xbox, PlayStation and Switch choices, `hud_bumper_style`, the Duke, Slim and 360 bumper and Start/Back choices, `keyboard_glyphs`, `menu_button_glyphs`, `menu_glyph_style` | Switch input devices. Check prompt text, glyphs and placement in the HUD and menus. |
| `player_names`, `player_name_scale`, `match_timer`, `time_remaining`, `kill_feed`, `text_chat`, `chat_style`, `scoreboard_team_layout`, `scoreboard_stats`, `scoreboard_background`, `scoreboard_background_color` | Check name placement, timers, messages, scoreboard columns, tint and pointer coordinates. |
| `anisotropic_filtering`, `per_pixel_lighting`, `structure_culling`, `model_detail`, `draw_distance`, `reversed_depth` | Compare oblique surfaces, moving models, distant geometry, cutouts, depth ordering and visibility counts. Record the device limit. |
| `shader_cache`, `texture_prepare_mb`, `mcc_texture_prepare_mb` | Compare a cold map load, first draw, reload and a fresh process. Keep the MCC and Xbox or Custom Edition budgets separate. Check the programs and bytes actually prepared. |
| `shadow_resolution`, `shadow_map_reuse`, `modern_shadows`, `soft_shadow_filter`, `environment_fixtures`, `emissive_shader_shadows`, `flashlight_shadows`, `flashlight_extra_slot`, `environment_sun`, `environment_distant_sun`, `sun_colour_tint`, `near_shadow_filter`, `sun_shadow_detail_range` | Repeat M5–M7 on a fresh map. Check Hard and both Soft filters under the same post-processing and sample counts as the performance run. |
| `plasma_occlusion`, `jackal_shield_lighting`, `weapon_glow`, `vehicle_lighting`, `world_lighting`, `needler_lighting`, `ammo_counter_lighting`, `fuel_rod_lighting`, `covenant_shield_lighting`, `muzzle_lighting`, `plasma_lighting` | Isolate the M6 emitters, compare occlusion and receivers, then combine them in the firefight. |
| `viewmodel_shield`, `first_person_legs`, `overshield_effect`, `shield_glow`, `shield_glow_intensity`, `shield_look` | Check the first-person model, recharge, damage and shield loss. Verify the effect disappears when the state ends. |

`screen_width` and `dxt1_astc` are Android settings. Check them with the
guest and host in M10.

## Device and frame lifetime

1. For the first desktop prototype try Vulkan 1.3 with dynamic rendering
   and synchronization2 enabled after querying support. Use one graphics
   queue with presentation if possible. Check the surface before committing
   to a family. Reject an unsupported prototype configuration with the
   missing capability and retain the working GL build. This is a prototype
   target, not a new minimum for players.
2. Record API and driver versions, vendor and device IDs, device and pipeline
   cache UUIDs, queue families, timestamp support, image format features,
   sample counts, depth and stencil sampling, independent blending,
   anisotropy, sampler limits, memory types, alignment, atom size and
   maximum allocations. Check exact image usages and extents. Decide on
   extension equivalents or an older render-pass path from device data
   before Android rollout. Do not require bindless textures, device addresses,
   mesh shaders, asynchronous compute or an extra transfer queue.
3. Keep one render-thread owner. Allocate command pools, descriptor storage,
   upload ranges, query slots and a completion fence per reusable frame.
   Start with three slots to match the desktop default. Test the configured
   queue limit independently of swapchain image count. Zero removes the
   pacing limit, never the requirement to prove storage is free.
4. Before reuse, wait for that slot, consume available results and release
   retired resources. Record offscreen work in engine order. Acquire the
   window image as late as practical. Wait at its first actual use. Reset
   the submission fence only when a submission will follow. Track acquire
   semaphores per slot and present-wait semaphores per acquired image.
   A rendering fence alone cannot retire the presentation engine's wait.
5. Submit ordered command buffers together by default. Measure whether an
   early shadow submission can overlap CPU preparation under MSAA. Avoid
   a per-pass queue submit. Fence completion, CPU callbacks and emulated
   vertical blank have distinct meanings. Keep polling input while minimized.
6. On zero extent suspend acquisition. On out-of-date, suboptimal or lost
   surfaces handle pending acquisitions and recreate the affected surface
   resources. Keep old views and present synchronization alive until safe.
   Use a conservative drain at a rare teardown boundary if necessary.
   On device loss stop submitting, log the last pass and map generation,
   discard invalid handles and return a controlled restart path. No
   mid-frame switch to another backend.

See [SDL surface creation](https://wiki.libsdl.org/SDL3/SDL_Vulkan_CreateSurface),
[dynamic rendering](https://docs.vulkan.org/refpages/latest/refpages/source/VK_KHR_dynamic_rendering.html),
[synchronization2](https://docs.vulkan.org/guide/latest/extensions/VK_KHR_synchronization2.html)
and [swapchain semaphore reuse](https://docs.vulkan.org/guide/latest/swapchain_semaphore_reuse.html).

## One indexed draw

1. Read inline D3D state at the call, including colour and depth targets,
   declaration, shader slots, constants, texture modes, palette, viewport
   and current feature state. Resolve resource identity before binding.
   Record only changed values. Do not serialize an entire device per draw.
2. Check the range, compute the actual minimum and maximum index, resolve
   base vertex and convert unsupported topology. Reuse the indexed extent
   and original mirror generations. Copy volatile inputs into owned storage
   before returning. An asynchronous consumer must never dereference a
   guest pointer after the game can change it.
3. Resolve texture dependencies, finalize the attachment set and determine
   sample count. A texture may require closing the previous rendering scope.
   Select the pipeline only after the actual attachment formats are known.
4. Reuse unchanged descriptor groups and dynamic offsets. Bind changed
   streams and state, issue the draw and increment the write generation of
   each affected subresource. Do not reorder translucent, stencil, decal,
   UI or destination-dependent operations. Only batch draws with equivalent
   state, resource dependencies and ordering.
5. Capture a diagnostic record on demand with sequence, view, target,
   pipeline key, resource generations and ranges. Compare against GL at the
   first differing operation. Keep tracing out of timed runs.

### Allocation and uploads

Use device-local blocks for stable buffers and images, mapped host-visible
ranges for staging, uniforms and frequent small writes. Test direct reads on
unified memory. Match memory type bits, alignment, dedicated allocation
requirements and buffer/image granularity. Check all size products and
offsets in wide arithmetic before narrowing for a 32-bit build. Map only
bounded windows. Track CPU virtual address space separately from GPU bytes.

Reserve all streams of a draw in one step. Use a bounded spill block on
wrap, then wait only on the oldest conflicting use if necessary. Flush
noncoherent writes and invalidate readbacks on atom-aligned ranges after
the appropriate completion. Never let two independent writers share a
noncoherent atom. Record high-water marks, spills, upload bytes, blocks
and waits. The GL capacities are stress cases, not mandatory reservations.
See [Vulkan memory allocation](https://docs.vulkan.org/spec/latest/chapters/memory.html).

Use separate generations for CPU content, backing allocation and GPU
writes. An address can identify a render target through several headers.
Key the backing by the resolved address, interpretation, scale, sample
count, mapping generation and owner lifetime. Invalidate all aliases when
storage is replaced. A descriptor refers to a particular backing and view.
Unlink a released object immediately, then free it after its last submission.
Include recorded but unsubmitted references in retirement. Cancel pending
uploads and compilation on map failure. Test same-address reuse with a
different format, owner and pixel layout. No global cache clear per draw.

## Shader translation and pipelines

Use the same decoded operands and combiner semantics for comparison. Keep
the first fixture small enough to debug instruction by instruction. Cover
swizzles, masks, simultaneous MAC and ILU writes, constant addressing, signed
texture inputs, saturate, mux, dot products, fog, final alpha and depth.
Confirm intermediate register values and final float and quantized output.
Add fixed function and immediate cases. Compare forward and reversed depth,
half-pixel offsets, viewport Y, winding, point size, scissor edges, polygon
offset and fragment coordinates with asymmetric test patterns. Apply each
coordinate conversion exactly once. Keep shadow depth independent of main
depth. Preserve the game's non-linear blending conventions.

**Proposed compiler path.** Build the first Vulkan shaders from explicit
Vulkan GLSL with fixed locations, descriptor bindings and uniform blocks.
Compile offline with external development tools for the synthetic tests.
Verify block offsets, array stride and matrix orientation against the C
layout. Keep static post and shadow shaders as source. Generate build
outputs separately. Do not embed hand-encoded binaries in C.

The game can encounter previously unseen combinations at runtime. A shipped
list of test shaders cannot cover those draws. For the independent runtime
path, implement a bounded SPIR-V writer for the operations Apollo actually
generates. Begin with a single translated vertex program and one final
combiner. Compare against the offline reference, validate every test module
with `spirv-val` and exercise both paths on the GPU. Only extend the writer
as new operations are tested. Specify how generated receivers call or
incorporate their lighting functions before accepting the first lit draw.
A prototype that needs an external compiler at draw time stays a prototype.
A runtime compiler dependency would require a separate project decision
on licensing, distribution and platform support. No third-party renderer
or compiler is part of this proposal.

Validate lengths, register numbers, stage indices, array accesses and emitted
word counts before allocating. Limit work on malformed input and give the
failing operation and key in diagnostics. Treat malformed cache records as
misses. No driver submission of arbitrary cached shader text or unchecked
bytecode. Keep diagnostic source dumps local and free of game assets.

| Layer | Identity and policy |
| --- | --- |
| Shader | Versioned translation rules, decoded program, declaration effects, sampler types, coverage, fog, depth and active feature variants. Exclude uniform values. Compare the complete canonical key after hashing. |
| Pipeline | Both shader identities, layout, vertex formats and strides where static, topology and restart, culling, front face, polygon mode, depth/stencil state, samples, colour formats, write masks and blending. Include each static state once. Set dynamic state explicitly on first use in every command buffer. |
| Descriptors | Group by lifetime. Put view and draw blocks in aligned ranges, ordinary textures and samplers in a material set, and lighting, volume and shadow views in a pass set. Use only bindings the shader needs. Keep layouts compatible where possible. Check the largest combined receiver against per-stage and per-set limits. |
| Constants | The 192 vec4 registers alone occupy 3,072 bytes. Reuse the last immutable range when unchanged. On change copy from the CPU shadow into a fresh range or use a proven smaller active span. Retain the serial optimization without modifying submitted bytes. Keep push constants small and query limits. |
| Disk | Separate portable recipes from driver pipeline cache bytes. Check header lengths, version, vendor, device, driver identity and pipeline cache UUID. Bound reads and writes, replace atomically and recover from refusal. Namespace by backend. Never feed a GL binary to Vulkan. |
| Preparation | Deduplicate requests, prioritize observed combinations at load, bound queues and memory, burn in actual pipeline variants and present progress. Give any worker immutable inputs and synchronize publication and cache access. First use must draw correctly, even on a cache miss. Record any synchronous wait. |

Test the largest model receiver early. The [GL bindings](../../port/linux/src/modern_shadows_gl.c#L1384)
can address four game textures, two distant sun layers, two occlusion
volumes, two local cubes, two environmental maps, a projector array and
two near sun layers. That is 15 potential sampled images in one material
family. Measure which are live per compiled variant. The caster uses a
separate alpha binding. Never assume a free binding from a single test
material. Check both sampler and sampled image limits. Preserve the signed
R32F sky eligibility value on static sun surfaces separately from D32F
posed depth and the D24 projector array.

For depth sampling, comparison samplers, anisotropy, border colours,
compression, attachment blending and sample masks check exact support.
Where independent attachment blends or a required blend factor are unavailable,
prove an equivalent path using attachment snapshots or separate passes
before enabling that configuration. A missing required draw blocks parity.
Do not convert an optional graphics loss into a silent benchmark win.

References include [SPIR-V](https://docs.vulkan.org/guide/latest/what_is_spirv.html),
[shader layouts](https://docs.vulkan.org/guide/latest/shader_memory_layout.html),
[device limits](https://docs.vulkan.org/spec/latest/chapters/limits.html),
[features](https://docs.vulkan.org/spec/latest/chapters/features.html) and
[pipeline cache headers](https://docs.vulkan.org/spec/latest/chapters/pipelines.html).

## Pass dependencies

Track the last access, stage, layout, written region and generation per
aspect, mip and layer. A rendering scope ends on an incompatible attachment
change or dependency. Preserve previous contents for partial views, clears
and returning passes. Discard only when the next operation overwrites every
needed pixel. Batch compatible barriers at the dependency. Start on a
single queue with no ownership transfers. Instrument every scope break.

| Producer → consumer | Required action |
| --- | --- |
| CPU writes → copy or shader read | Complete and flush mapped writes before submission. Order transfer writes before vertex input, index, uniform or sampled reads according to actual use. |
| Shadow generation → filter | Order early and late depth writes before fragment reads. Transition the affected face or tile's containing subresource. Keep unmodified faces intact. For view copies, order source and destination transfer accesses and resume with preserved depth. |
| Colour target → texture or post pass | End writing, resolve the latest dirty generation if needed and make the result readable. Match the sampled mip chain. If the draw also writes that subresource, snapshot the required previous contents. Never rely on implicit feedback. |
| Scene depth/stencil → sun and fixtures | Preserve multisample information until the eligible receiver sample is selected. Read a legal view or explicit copy. A generic depth resolve can select a foreground model while the receiver stencil refers to the BSP. |
| Flares → delayed CPU result | Prefer exact counts. Query precise support, compare the independent counter path and retain the small-pass threshold as an experiment. Order counter writes before copy, then read after completion and invalidate as needed. Track slot and test serial. Never overwrite a pending query. |
| Lightmap → bloom → tone map → AA → UI | Preserve the extra mask attachment, colour and alpha ownership, view boundaries and SDR/HDR formats. Reuse scratch only after its last read. Compare each intermediate image. |
| Final colour → output | Capture the expected pre-output image, composite letterboxing and calibration, apply the requested conversion once and transition the acquired image for presentation. Test minimized and resized surfaces and a loading frame with no world. |

See [synchronization examples](https://docs.vulkan.org/guide/latest/synchronization_examples.html),
[fragment operations](https://docs.vulkan.org/spec/latest/chapters/fragops.html)
and [precise occlusion queries](https://docs.vulkan.org/spec/latest/chapters/queries.html).

## Lighting and shadows under load

- Keep selection, eligibility and collision history in the existing game
  modules. Pass the actual per-view decisions to the backend. Give every
  published map a complete identity including projection, pose, cutout
  state, opacity, view and valid layers. Compare against a forced redraw
  in diagnostic runs. Preserve the exclusion of a caster separately from
  its ability to receive light.
- Reuse immutable mesh buffers. Upload poses and per-light data once per
  change. Cache empty faces, common world geometry, eligible view regions,
  static fixtures, sun tiles and dynamic batches under the conditions in
  the [audit](opengl_renderer.md#depth-generation-and-receivers). Preserve
  flashlight, close, contact, far and scoped projections and model slots.
  Distinguish safe culling from an incomplete submission.
- Build the scalar reference for both Soft filters before introducing
  gathers, unrolled probes or early exit. Compare against the same depth
  image, receiver positions and gradients. Test [Radeon grain](renderer_validation.md#radeon-soft-shadows)
  independently on Vulkan. Keep the GL workaround in its existing path.
- Measure tile updates, projection cost, caster count, filter taps and
  memory transfers together. A saving in geometry can be outweighed by a
  depth copy. Retune copy versus redraw only with identical coverage.

A D32 cube uses `6 × side² × 4` bytes before allocation overhead. These
figures exclude sun, spots, scene, samples, previous generations and driver
storage. They describe an upper-bound scenario for cube images alone.

| Side | One cube | Eight world cubes | Eight world plus eight view cubes |
| ---: | ---: | ---: | ---: |
| 1,024 | 24 MiB | 192 MiB | 384 MiB |
| 2,048 | 96 MiB | 768 MiB | 1,536 MiB |
| 4,096 | 384 MiB | 3,072 MiB | 6,144 MiB |

Allocate view storage only on demand. Avoid duplicating all persistent
depth per frame in flight. Order reuse after the last read and measure any
resulting dependency. Track heap pressure and allocation failures, test
resize with old work pending and preserve the last valid resource until
the replacement succeeds. Reclaim unused transient storage first. Keep
fallback visible in diagnostics. Never silently lower the quality preset.

## Platform boundaries

| Target | Approach and first proof | Decisions before deployment |
| --- | --- | --- |
| Windows and Linux | Start with the existing 32-bit ABI. Load the matching Vulkan loader dynamically and create an SDL Vulkan window. Test offscreen readback first, then acquire, resize and present. Keep the game executable name and comparable driver settings. | Check loader absence, hybrid GPUs, memory pressure, focus, V-sync, VRR, 10-bit and HDR on real displays. Include NVIDIA, AMD and Intel on Windows, Mesa and proprietary drivers on Linux. |
| Android | Keep the ILP32 guest. Put native Vulkan objects, allocation, window and queue calls in the 64-bit host. Use typed IDs, fixed-width fields, bounded offsets and explicit ownership across the bridge. Start with a validated upload and one indexed draw. | Batch submissions across the boundary after parity. Test texture and geometry policies independently, surface loss, resume, rotation, tile bandwidth, thermal throttling and low-memory devices. Preserve existing GLES coverage. Enhanced desktop effects on mobile need separate capability and performance decisions. |
| Browser | Keep WebGL 2 working throughout. Share decoded semantics and fixtures. Implement WGSL and a WebGPU backend with worker-safe device creation, asynchronous pipelines and readback. | Browser code has no direct native Vulkan surface. Check adapter limits, compressed formats, loss, cross-origin setup and unsupported browsers. Require a working replacement before removing WebGL. |

### Android

1. Keep the current [guest imports](../../port/android/host_imports.list),
   [runtime declarations](../../port/android/guest/runtime/guest_host.h)
   and [host build](../../tools/android_build.py#L614) as the ABI reference.
   Add a small explicit interface for device capabilities, bounded command
   batches, upload storage, completion and errors. Preserve existing GLES
   imports. Do not marshal Vulkan structures containing native pointers.
2. Validate sizes, offsets, counts, alignment, handle generations and
   command order on the host. Copy volatile inputs at draw time. Bound
   outstanding batches and pin their backing until completion. Split an
   oversized frame at a safe point and preserve load operations. Return
   results with the original test and view serials. Compare host crossings,
   copied bytes, CPU time and GPU stalls per frame.
3. Select a device path from capabilities. Check sampled, filterable and
   renderable formats separately. Exercise direct block uploads, CPU decode,
   ASTC eligibility, CE texture handling, static registration and streaming.
   Keep [device compatibility policy](../../port/android/include/android_render_policy.h)
   for GLES. Reproduce its correctness cases on Vulkan before deciding which
   workarounds apply. Keep depth and colour on tile where possible without
   discarding data that will be sampled.
4. Test surface creation before the first frame, surface loss during
   loading, rotation, background and foreground, screen lock and low memory.
   Recreate dependent targets and viewport mapping. Verify touch overlays,
   controls and actual display refresh. Test physical Adreno and Mali devices
   plus emulator coverage separately. Verify both guest and host, APK and
   native dependencies. [Android guidance](https://developer.android.com/games/develop/vulkan/native-engine-support)
   explains why version alone is insufficient.

### Browser

1. Keep the existing [worker and build](../../port/web/README.md) and
   [WebGL host](../../port/web/src/web_gl_host.c) available. Prototype
   adapter and device requests on the rendering worker, canvas configuration,
   resize, presentation and a readback under the deployed isolation headers.
   Select the fallback at startup before binding an incompatible canvas
   context. Test both paths with the same imported data.
2. Reuse the decoded instructions and semantic tests. Generate WGSL for
   dynamic combinations. Define binding groups, explicit alignment, texture
   types, fragment outputs and the CPU block layout. Check compilation
   diagnostics and device limits. Use asynchronous pipeline preparation
   during loading, then require the correct pipeline for every draw.
   No translated shader may depend on sharing a native driver binary.
3. Use bounded upload blocks and cache immutable geometry. Retain page-hash
   invalidation, correct BGRA interpretation, rebased-index tests and texture
   feedback snapshots. Re-evaluate chunk reuse and base vertex on WebGPU.
   Validate buffer-write and texture-row alignment, compression and
   depth/stencil formats. Keep pending maps, downloads and GPU buffers within
   the wasm32 memory budget.
4. Use asynchronous completion and readback with slot and frame identity.
   Never wait synchronously for a promise on the worker. On device loss,
   abandon outstanding requests by generation and present a controlled
   recovery path. Test adapter refusal, unsupported formats, hidden tabs,
   browser focus, canvas resizes and repeated map changes. Check the site,
   worker and service-worker cache as one revision.
5. [WebGPU](https://www.w3.org/TR/webgpu/) exposes a browser API. Apollo
   cannot choose the browser's underlying native driver. Report this as
   WebGPU coverage even when the browser uses Vulkan internally.

### Renderer selection after M8

Keep OpenGL as the default through M8. Roll out Auto separately on
each platform once its comparisons and recovery tests pass. Keep both
renderers available in the same installation.

| Milestone | Platform | Auto tries first | Fallback |
| --- | --- | --- | --- |
| M9 | Windows and Linux | Vulkan | OpenGL |
| M10 | Android | Vulkan | OpenGL ES |
| M11 | Browser | WebGPU | WebGL 2 |

In M9 add a **Renderer** selector to **Video Setup** in both desktop
menu styles. Offer **Auto**, **Vulkan** and **OpenGL**. Show the active
renderer separately so a player can see what Auto selected. Use the
same setting for the menu and `config.toml`. Cancel restores the previous
choice. When a saved change requires a restart, offer **Restart now**
and **Later**. Warn before leaving a game. Choosing Later must leave
the running device and session intact. Check that the next launch
honours the saved setting and that a temporary override does not
overwrite it. Adapt the choices to the platform in M10 and M11.

Use this desktop help hint. Check the line breaks in both menu styles
at original and native resolution.

> What renderer the game uses. Auto is Vulkan in most cases. If your device doesn't support Vulkan, Auto will fall back to OpenGL.

Auto may select OpenGL only when the initial capability check confirms
that Vulkan is unsupported, before the game reaches the main menu or
loads a map directly. On the web apply the same rule to WebGPU and
WebGL 2. Release the probe's resources before creating the fallback
window. Preserve the player's saved renderer and quality settings.
Once selected, keep that renderer for the entire session.

Show the unsupported-device notice once, using the renderer names
for the platform. On Windows and Linux use this wording.

> Your device doesn't support Vulkan. OpenCE will use OpenGL.

If Vulkan fails to start, record the reason in `halo.log` and ask
before starting OpenGL. This includes an explicit Vulkan request on
unsupported hardware, missing or invalid shaders, failed queries,
allocation errors and failures presenting the first frame. For example,

> Vulkan failed to start due to missing or unreadable shaders. More details can be found in halo.log. Switch to OpenGL?

**Just this once** preserves the saved choice. **Always** saves OpenGL
after it starts. **Cancel**, Escape and closing the prompt exit the
game. Check read-only settings, temporary environment overrides and
OpenGL startup failures. Hidden runs must exit on an error without
opening a dialog. Automated comparisons must request a specific
renderer and fail if it cannot start.

Once Vulkan starts, never change renderer. Recreate an out-of-date
swapchain normally. When continuing would be unsafe, flush the cause
to `halo.log`, show the error and exit without waiting on failed
submissions. For example,

> Fatal error: Vulkan crashed due to a lost connection to the graphics device. More details can be found in halo.log. Restart your game and try again.

Check the release build with no console. The log should identify the
stage, operation, result, GPU, driver, graphics settings and frame
where known. Check that the next launch preserves the failure and
that an unwritable log is reported honestly.

### M9 Windows results

On the same i7-14700K and RTX 5070 Ti with NVIDIA 621.47, the two
renderers and the M8 reference matched on all 348 outputs before timing.
The [24 recordings](vulkan_m9_windows.csv) used the M0 routes and
settings above. Each row below is one continuous 180-second pair, run
offline in hidden OpenCE.exe processes. OpenGL reported driver threading
on. These measure game frame intervals. They cannot measure physical
display latency.

| Route | Shadows | M0 FPS | OpenGL FPS | Vulkan FPS | Vulkan p99 ms | Vulkan p99.9 ms |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Tropical Standard | Hard | 334.78 | 326.32 | 357.89 | 3.94 | 4.28 |
| Tropical Standard | Soft Fast | 309.80 | 306.04 | 344.87 | 4.16 | 4.59 |
| Tropical Standard | Soft PCSS | 278.96 | 275.67 | 310.23 | 4.64 | 5.04 |
| Tropical East | Hard | 282.25 | 273.76 | 301.99 | 4.14 | 4.56 |
| Tropical East | Soft Fast | 263.61 | 264.00 | 287.25 | 4.29 | 4.59 |
| Tropical East | Soft PCSS | 228.79 | 220.74 | 259.65 | 4.88 | 5.45 |
| Two Betrayals fixed | Hard | 256.29 | 240.34 | 334.14 | 4.49 | 5.44 |
| Two Betrayals fixed | Soft Fast | 241.71 | 221.83 | 303.73 | 5.13 | 6.00 |
| Two Betrayals fixed | Soft PCSS | 204.04 | 191.66 | 253.10 | 5.78 | 6.58 |
| Two Betrayals moving | Hard | 271.45 | 243.68 | 342.62 | 4.39 | 5.33 |
| Two Betrayals moving | Soft Fast | 239.62 | 228.99 | 322.67 | 4.69 | 5.63 |
| Two Betrayals moving | Soft PCSS | 225.74 | 199.55 | 269.37 | 5.58 | 6.43 |

Vulkan beat both FPS references and improved the first and worst
minutes, 1% and 0.1% lows, frame time percentiles, maximum interval,
time below 240 FPS and longest stretch below 240 in every pair. The
first, middle and last 30 seconds also favoured Vulkan on average FPS
in all 36 windows. These windows share one run per renderer. Keep the
whole recording for [pacing checks](renderer_validation.md#paired-runs).

Two attempts had external CPU interference. Another skipped tick 546
on Tropical East. All three were repeated. OpenGL ran slower on East
Hard and PCSS with higher background CPU use. Even against the fastest
earlier M9 OpenGL runs (287.5 and 232.9 FPS), Vulkan led by over 14 and
26 FPS respectively. In the fixed Hard firefight at tick 5665, the
median of nine Vulkan intervals rose to 5.56 ms. The worst such OpenGL
window was 5.44 ms, within the spread of earlier OpenGL measurements
(5.41–6.50 ms). The longest Vulkan interval was 7.98 ms.

Peak Vulkan process residency was 1,471 MiB against 1,006 MiB for
OpenGL. Peak dedicated GPU memory was 2,832 against 3,385 MiB. Compare
live allocations separately from peaks. Median change in residency
between the early and late samples was −5.8 MiB for Vulkan.

On Tropical Standard with Hard shadows and an empty application cache,
the first turn towards the sun compiled five pipelines together. Moving
those passes to map loading reduced the longest interval at tick 468
from 755 ms to 3.06 ms. The driver cache was left intact. On subsequent
visits, drivers with cache control can report which pipelines need
compilation during loading.

### M11 main menu version and renderer

On every platform, replace the main menu's Xbox build number with
two lines. Centre the second line beneath the first using the same
horizontal midpoint, even when the release name changes length.

| Build | First line | Second line on desktop and Android |
| --- | --- | --- |
| Release | OpenCE 1.1.2 | Vulkan or OpenGL |
| Hotfix | OpenCE 1.1.2a | Vulkan or OpenGL |
| Testing or local | OpenCE dev build | Vulkan or OpenGL |

The release numbers above are examples. Use the version supplied by
the [release workflow](../../.github/workflows/build.yml) through
`HALO_BUILD_VERSION`. The [release tool](../../tools/release.py) reads
the version from the release or hotfix PR merged into `main`. Use
`OpenCE dev build` when the release version is empty, even if the
build has a CI run number.

Use **OpenGL** for the Android OpenGL ES renderer. In a browser use
**WebGPU** or **WebGL 2** on the second line for every build.
Show the active renderer after startup or recovery. Never display
Auto or a saved choice that did not start. Keep the change local to
the menu. Preserve the build strings used for maps and saves, the
network version and the updater's numeric build identifier.

Compare both menu styles with each renderer and after fallback.
Check font widths, line spacing, clipping and centring with high
resolution text on and off, at original and native resolution, on
both narrow and wide screens. Include development, release and
hotfix strings in the comparisons.

## Delivery order

Each row is a milestone to divide into reviewable changes. Each change
includes tests for its new behaviour. Keep parity evidence beside the
revision that produced it. Keep captures, maps, device caches and local
shader dumps out of commits.

Before signing off each milestone, review the combined changes against
`testing`, including tests and documentation. Follow [Apollo's final
review](../../AGENTS.md#final-review) and [simplification pass](../../CODINGSTANDARDS.md#final-pass).
Address findings, rerun affected checks and record the results and gaps
before starting the next milestone.

| Step | Deliverable | Condition to advance |
| --- | --- | --- |
| 0 | Record [reference runs](renderer_validation.md), shader keys, pass counts, timings and cold load behaviour. Start with the [Windows OpenGL results](opengl_m0.md). | Repeated runs establish retention targets and variance by scene and filter. Draw traces can identify the first divergence. |
| 1 | Offscreen native Vulkan fixture with device report, allocation, clear, indexed draw, readback and resize. No engine change. | Exact coverage and colours on a small asymmetric target, clean validation, forced allocation failure and repeated teardown. |
| 2 | One real NV2A vertex program and combiner, ordinary texture, constants, sampler and explicit pipeline. Add a synthetic Soft receiver for early driver testing. | Compare GL, CPU and Vulkan outputs. Verify a cold miss and a warm hit. Reject invalid inputs without a GPU fault. |
| 3 | Expand the runtime translator, allocation and caches, resource locks, mirrors, index paths, immediate and fixed function draws. | Differential fixtures for every supported stage mode, format and primitive, including changing addresses and constants. No mandatory external compiler at runtime. |
| 4 | Link an opt-in desktop device. Draw front buffer, startup, menus, text, HUD, loading and one complete stock scene. | No stray GL calls, correctly paced presentation, null server still runs. Restart, resize, fail a load, return to menus and change map families. |
| 5 | Render targets, Classic shadows, transparency, decals, water, mirrors, particles, fog, flare queries and screen effects. | Matched intermediate images and query histories, no accidental feedback or foreground halos. Check each split and secondary view. |
| 6 | Dynamic emitters, volume uploads, model slots, local Hard cubes, first-person exclusions and cached faces. | Check cold firing, sustained bursts, active camouflage, vehicles and cutouts. Compare forced redraw against reuse and measure the heavy minute. |
| 7 | Environmental projection, fixtures, flashlight, sun tiles, distant coverage and both Soft filters. | Run the Radeon matrix, verify each light family in isolation and combined, check scope and moving transitions. Report unverified hardware explicitly. |
| 8 | Match post-processing, AA, HDR and its calibration menu, all three decal projection modes, presentation, high-resolution imagery, mods and map-family rendering. | Run the [display checks](#display-checks-by-caller) and [visual comparisons before timing](renderer_validation.md#before-timing-a-windows-build). Require matching passes, captures, UI, FPS and frame pacing. |
| 9 | Optimize measured bottlenecks individually and together. Complete desktop [renderer selection](#renderer-selection-after-m8) and recovery. | Repeat M8 after each rendering change. Pass pacing, memory, latency and [performance gates](renderer_validation.md#decision-rule) on all twelve frozen cases. Verify Auto and explicit choices before changing the desktop default. |
| 10 | Android host integration, surface lifecycle, uploads, full existing Android feature set and fallback. | Physical-device parity, thermal runs, emulator checks and no new import or ABI mismatches. |
| 11 | Browser WGSL translation, worker integration, image comparisons, device loss and fallback. Show the [version and active renderer](#m11-main-menu-version-and-renderer) on every platform. | Compare WebGPU and WebGL 2 across supported browsers. Preserve playback on browsers without WebGPU. Check the two-line label on all four platforms. |
| 12 | Assemble [one Vulkan branch for OpenCE](#m12-integrate-the-vulkan-milestones-for-opence) from the latest OpenCE `testing`. | Verify the combined changes and hand the branch to the maintainer for a single OpenCE PR. Keep all fallback renderers. |

For M10 and M11 repeat the decal and HDR checks against the platform's
existing renderer. Include the half-float capability check, the fallback
when it fails and the alpha mask used for reflections. Keep the desktop
HDR display and calibration controls out of the mobile and web menus.

### M12 Integrate the Vulkan milestones for OpenCE

After M11, fetch OpenCommunityEdition/OpenCE `testing` and record its
commit. Create a fresh integration branch at that commit. Keep the
individual Apollo milestone PRs as the review history. The final branch
must contain the work from M0 through M11, including fixes made during
review, tests, build changes, documentation and the frozen reference.

1. Inventory the merged Vulkan changes in order. Apollo PRs
   [#1](https://github.com/chestahh/Apollo/pull/1) through
   [#4](https://github.com/chestahh/Apollo/pull/4) cover the initial
   work through M7. Continue with the separate M8–M11 PRs. Account
   for follow-up commits and changes already present in OpenCE.
2. Keep a list of the source commits and where each change landed.
   Use `git cherry-pick -x` for individual commits from the fork.
   Inspect merge resolutions separately for fixes absent from those
   commits. Exclude the independent launcher work in Apollo PRs
   #5–#10. Preserve later OpenCE changes. Check the resulting file
   list and diff against the recorded OpenCE base, including the
   original M0 results.
3. Review the complete diff against OpenCE `testing` using the current
   project guidance. Recheck every platform's renderer selection,
   fallback, menu and recovery paths. Repeat the visual comparisons
   before timing and check all twelve M0 targets, paired OpenGL pacing,
   Android and browser results. Resolve any regression on the combined
   branch. Verify desktop Vulkan directly as well as all four CI builds.
4. Fetch the base again before handoff. If it moved, integrate the new
   changes and repeat review and verification on the final revision.
   Publish the branch to Apollo and keep it available for review. Give
   the maintainer the base and head commits, comparison link, test
   evidence, before-and-after images, PR description and reviewer's
   guide. The maintainer opens the single OpenCE PR. Leave the branch
   on Apollo for that PR. M12 ends at handoff, without a merge into
   Apollo `testing` or a push to OpenCE.

### Build and rollback checks

- The platform generators discover C sources by directory. Inspect
  [Windows](../../tools/windows_build.py#L440), [Linux](../../tools/linux_build.py#L652),
  [Android](../../tools/android_build.py#L503) and [web](../../tools/web_build.py#L247)
  before adding files. Explicitly select the implementation and prerequisites.
  Keep Vulkan headers and link requirements out of unrelated targets.
- Use separate build directories or checkouts for the reference and candidate.
  Preserve the original configure options. Run Windows and Linux builds and
  the affected harness. Run `ninja android` and `ninja web` for shared code
  and build changes. Check the Android import list, guest ABI and web function
  signatures. Keep deterministic simulation flags. Verify the dedicated server
  and cross-build gameplay when integrating the renderer.
- A future startup setting belongs in [port_config.c](../../port/linux/src/port_config.c)
  with default, environment override and platform documentation. Keep existing
  quality settings and saved preferences. Generate any menu changes through
  the existing scripts. Record the selected and effective renderer at startup.
- Release partial state after a startup failure. Only Auto's pre-menu
  capability check can select a fallback. Explicit test runs must fail visibly.
  If a milestone regresses parity, retain the previous opt-in build and the
  GL default. Bisect with the same capture. Avoid rewriting unrelated engine
  code to accommodate a backend.
