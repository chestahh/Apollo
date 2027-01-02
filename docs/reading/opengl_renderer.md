# How Apollo draws a frame

Source audit of `testing` at `398e96e0e46cfb1467c323deaed06cbc58d42ca7`.
The [Vulkan design](vulkan_renderer.md) proposes the replacement.
The [validation plan](renderer_validation.md) defines how to compare them.
This is a source and history review. It establishes which work the renderer
avoids and when it must do that work again. The cost on each GPU still needs
a frame trace. Numbers below are code limits or derived storage estimates.

**Keep the decisions that let the engine skip work.** A faster draw call
cannot recover time spent rebuilding unchanged sun tiles, decoding the same
texture twice or compiling a pipeline during the first firefight. The most
dangerous changes are losing resource identity, reordering writes and reads
of the same surface, and counting missing draws as a speedup.

## Follow a frame

1. [Structure visibility](../../source/structures/structure_visibility.c)
   uses [structure_culling.c](../../port/linux/game/structure_culling.c).
   The default mask 31 combines triangle frustum, group facing, triangle
   facing, smaller groups and near-first cluster traversal. Groups use
   boxes and normal cones. Construction has a 64 MiB budget and buckets
   hold up to 64 surfaces. Preserve the stock traversal fallback, multiple
   cluster ownership and mask 0. Compare submitted surfaces and overdraw.
2. [render.c](../../source/render/render.c#L350) calls
   `modern_shadows_prepare` per view, draws objects, preprocesses the BSP
   and marks eligible lightmap receivers. Flare visibility tests precede
   object shadows and diffuse lights. The [object shadow pass](../../source/render/render_objects.c#L588)
   projects sun and spots. Decals, diffuse texture, specular, reflections,
   transparency, fog, particles and flares depend on that order. Preserve
   the two transparent queues, mirrors and secondary views.
3. The [Xbox draw routines](../../source/rasterizer/xbox/rasterizer_xbox_draw_primitives.c#L1239)
   call the [port's D3D8 inlines](../../port/include/xdk/xdk_d3d8.h#L790).
   An indexed primitive becomes an index pointer and a vertex count.
   `D3DDevice_DrawIndexedVertices` calls `prepare_draw`, selects a buffer
   path, determines the index extent and binds only the needed vertex range.
   The inline state arrays are authoritative even if no setter ran.
4. In [d3d8_gl.c](../../port/linux/src/d3d8_gl.c#L6652), `prepare_draw`
   reads the selected program and render state, resolves textures **before**
   binding targets, applies raster state, selects a program, then updates
   constants, light bindings and uniforms. Resolving a texture can itself
   change the active framebuffer. Trace immediate and non-indexed draws too.
5. Each primary view runs [bloom, tone mapping and AA](../../source/render/render.c#L432)
   over its own rectangle before the interface, flash and menus. The
   [present path](../../port/linux/src/d3d8_gl.c#L10071) resolves the back
   buffer, handles capture, fits the window, presents, collects older
   visibility results and rotates storage. A loading update can use the
   front buffer without a normal gameplay frame.

All device line links below refer to that revision. Test names without a
path refer to [tools/harness/tests](../../tools/harness/tests). A test
listed here is a coverage lead. Many exercise selected C functions with a
fake device and cannot verify actual pixels or timing.

## State, shaders and loading

| Source | Work avoided and invalidation rules | What to observe |
| --- | --- | --- |
| [Device state](../../port/linux/src/d3d8_gl.c#L1961) | Shadow the current program, raster and texture bindings. Desktop separates vertex formats from stream offsets and hashes layouts into 64 buckets. Track disabled attribute values and the element buffer per VAO. External passes, clears, deletion and name reuse invalidate affected state. | State calls per draw, restored bindings after shadows, post and loading. |
| [Vertex programs](../../port/linux/src/nv2a_vsh.c#L167) and [device slots](../../port/linux/src/d3d8_gl.c#L4622) | Decode declarations separately from instructions. Cache translation for the selected program, including immediate, packed input, lighting and plasma variants. Keep the 136 program slots, 16 attributes, 192 constants biased by 96, fixed function transforms, position correction, depth bias and height fade. | Program variants and first use, matching positions across multipass draws and scope blur. |
| [Combiners](../../port/linux/src/nv2a_psh.c#L68) and [shader keys](../../port/linux/src/xgpu.h) | Specialize the four texture stages and general and final combiners. Remove changing combiner colours from the key and upload them separately. Keep texture kind, dot mapping and depth writes, kill, fog, alpha tests, source blend, MSAA coverage, lighting and material options. Only discard provably dead outputs. | Count distinct keys, generated sources and links separately. Change a constant without creating a variant, then change a sampler type or filter. |
| [Lookup and linking](../../port/linux/src/d3d8_gl.c#L4881) | Four recent fragment keys precede hashed lookup. Fragment and program tables have 1,024 buckets each. Different keys can emit identical source. Compare bytes after hashing and defer compilation until needed. Cache uniform locations and initialization per link. | Hits by layer, compile and link time, first-use spikes, collisions and failed variants. |
| [Constant updates](../../port/linux/src/d3d8_gl.c#L6799) | Track register serials, a dirty interval and a 1,024-entry change log. For a recently used program walk up to 192 changes, otherwise scan live register serials. Upload the affected span when locations are consecutive. Cache converted draw uniforms and compare values. | Bytes and calls per draw, alternating old and new programs, inactive registers, nonconsecutive locations. |
| [Sampler cache](../../port/linux/src/d3d8_gl.c#L5549) | Probe 512 slots keyed by 11 state words. After 384 cached samplers, new states use the stage sampler. Preserve LOD bias on ES, address and border rules, HUD sampling and the exclusion of palettized bump maps from anisotropy. | Sampler creations, cycling states and glancing-angle specular noise. See `test_anisotropic_bump.py`. |
| [Desktop disk cache](../../port/linux/src/d3d8_gl.c#L845) | Select the file by vendor, renderer and GL version. Index binaries by shader hashes and read data on demand. The file restarts past 64 MiB. Load map lists and shared programs before play. A driver rejection must still allow source linking. | Cold, warm, corrupt and rejected entries. Separate driver cache effects from the game cache. |
| [Observed recipes](../../port/linux/src/shader_prepare.c) and [material preparation](../../port/linux/game/material_prepare.c) | Automatic desktop preparation bounds recipes at 512 pairs and 65,536 bytes per source. Material limits are 512 materials, 4,096 bitmaps and 8,192 draws. Validate records before use, retain prepared and observed pairs and handle quit without unload. | Loading duration, first appearance of a previously unseen effect, memory at unload. |
| [Shadow preparation](../../port/linux/src/d3d8_gl.c#L5302) | Deduplicate shader pairs, overlap linking where supported, finish work across loading updates and warm each program on a scratch framebuffer and VAO. Keep the loading target live. Separate this work from optional recipe recording. | Time between loading updates, duplicate links, cache misses at first shot and recovery on failure. |
| [Program fallback](../../port/linux/src/d3d8_gl.c#L5423) | Retry a lightmap without the bloom mask first. Track plasma and ordinary failures separately. Retry compatible slot and projector variants before cancelling a failed receiver. Preserve per-vertex lighting as a last resort. | A failure must stay local. Count skips and degraded draws even when a picture is visible. |

The shader binary cache defaults on for desktop. Recipe preparation defaults
off. Loading-time texture budgets default to zero. [port_config.c](../../port/linux/src/port_config.c#L337)
sets these independently. Profile each combination before attributing a hitch
to compilation. See `tools/test_shader_prepare.py`, `tools/test_material_prepare.py`,
`test_dynamic_shader_isolation.py` and `test_surface_bloom.py`.

## Geometry and resource lifetime

[Resource registration and locks](../../port/linux/src/d3d8_resources.c)
present Xbox headers, pitches and addresses to the game. A CPU can overwrite
those bytes immediately after a draw. A draw must see the bytes that existed
when it was issued. CPU ownership ends separately from GPU completion.

| Path | Current optimization | Failure to test |
| --- | --- | --- |
| [Page tracking](../../port/linux/src/memory_watch.c) and [Windows exceptions](../../port/windows/src/win32_memory_watch.c) | Protect watched 4 KiB pages, mark a write and advance generations. Explicit write preparation cooperates with locks and file reads. [Browser hashing](../../port/web/src/web_memory_watch.c) spaces checks of stable pages. Android has host tracking and a hash path for emulation. | Overwrite the same address, cross a page boundary, load over a map and exercise the generation high bit. Never treat a hash as proof of current ownership. |
| [Geometry mirror](../../port/linux/src/d3d8_gl.c#L7132) | Lazily populate 4 MiB segments and upload stale page runs. Four frequent rewrites no more than two frames apart make a page volatile for 600 frames. Stream volatile, out-of-window and cross-segment ranges. | Count hits, stale bytes and fallbacks. Exercise an address that changes from persistent to volatile and back. |
| [Indices](../../port/linux/src/d3d8_gl.c#L7348) | Cache lower and upper bounds in 4,096 slots with generation checks. Rebase the stream range and use base vertex where available. Windows shares uploads of immutable [BSP light indices](../../source/structures/structure_render.c#L1002) within the light pass. | A later pass can reuse the pointer for new indices. Test a ring wrap between draws and end the batch on every exit. |
| [Streaming](../../port/linux/src/d3d8_gl.c#L7887) | Reserve all streams of a draw together, round allocations and orphan on exhaustion. Desktop capacity per pair is 32 MiB vertices plus 8 MiB indices. Non-Android uploads up to 64 KiB are split into 4 KiB pieces to avoid Mesa queue drains. | Measure bytes, orphan count, wait time and peak storage separately. A buffer wrap between stream bindings loses earlier data. |
| [Desktop rotation](../../port/linux/src/d3d8_gl.c#L3438) | The exact GL vendor `ATI Technologies Inc.` gets three pairs, with one pair if extra allocation fails. Other desktop drivers start a single pair full each frame to force fresh storage on first upload. GLES rotates three 16 + 2 MiB pairs behind host fences. | History `78e37ab7f` reports a cost to rotation on RTX 5070 Ti and suspected firing stalls on RX 9070. The latter needs a real retest. Hardware policy for Soft has a different predicate. |
| [Primitive assembly](../../port/linux/src/d3d8_gl.c#L8526) | Reuse sequential quad indices on desktop within the 16-bit range. Convert indexed quads separately. Immediate draws retain attribute defaults and first writes. Preserve degenerate strip joins, colour packing, stride and winding. | Compare topology, first/last vertex, odd offsets, maximum quad batch, nonzero base, missing attributes, immediate HUD and fixed function menus. |
| [Android static buffers](../../port/linux/src/d3d8_gl.c#L7394) | The geometry compatibility path declines general mirrors, searches sorted registered ranges and otherwise streams current bytes. The loader invalidates overlapping ranges. Up to 128 sampled words detect some unannounced changes. Retire names on the drawing thread. | Sampling cannot prove immutability. Check reload with changed middle bytes, emulator, device policy and base-vertex support. Keep the separate CE texture policy. |
| [Web streams](../../port/linux/src/d3d8_gl.c#L7798) | Reuse size-class chunks to avoid rewriting a buffer a previous draw reads. Cache vertex arrays up to 4,096 in 8,192 slots. [Rebased indices](../../port/linux/src/d3d8_gl.c#L8641) use an 8 MiB buffer per ring entry and four probes per lookup. ES also handles BGRA attributes on upload. | Compare stable and streaming geometry, per-ring copies, cache eviction and WebGL feedback under memory pressure. |

Useful checks include `test_desktop_stream_buffers.py`,
`test_bsp_light_indices.py`, `test_structure_culling.py`,
`test_structure_render_ranges.py`, `tools/test_memory_watch.py`,
`tools/test_host_watch_hash.py` and the Android mirror, policy and fence tests.

## Textures, UI and render targets

| Owner | What is reused | Invalidation and comparison |
| --- | --- | --- |
| [Xbox decoder](../../port/linux/src/xbox_textures.c#L45) | Size and pitch calculations, linear and swizzled formats, block-local conversion, palettized colours, mip and cube face layout, 3D slices. Upload DXT blocks where supported, otherwise decode or use the optional DXT1 to ASTC path on eligible ES hardware. | Validate sizes before touching pixels. Compare alpha and channel order, partial final blocks, edge dimensions, animated palettes and signed bump components. |
| [Pixel cache](../../port/linux/src/xbox_textures.c#L1549) | 4,096 buckets, 512 recent lookups, 16 recently seen palettes, up to eight palette variants per texture. Compare palette contents even when the pointer repeats. Watch generations and sweep idle entries at roughly 10 s intervals with a 30 s idle limit. | Check evictions, changing a single palette entry, CE registration replacement, HUD toggles and map unload. Test that a freed GL name cannot remain bound in the cache. |
| [Stage reuse](../../port/linux/src/d3d8_gl.c#L6008) | Eight ways per stage for eligible direct lookups. Check the header, sampler inputs, configuration, lookup serial and watch serial. A new frame changes the lookup serial. Skip unused modes. A mod HUD substitution must never enter an ordinary world lookup. | Compare hits per stage, invalidations and duplicate uploads. Change only one input at a time. |
| [CE order and alpha](../../port/linux/src/xbox_textures.c#L900) | Keep CE registration and channel order local. Reuse evidence that a mask is opaque only while the source is valid. Preserve eight alpha bits for linearly filtered coverage. | Release headers before reuse, clear bound stages at unload, test scrolling grates and animated masks. |
| [MCC bridge](../../port/linux/src/mcc_texture_bridge.c) | 512 buckets, independent immutable pixels, explicit linear dimensions and pitch, metadata-only preparation, palette checking and lazy mask storage. Reuse bounded [decode scratch](../../port/linux/src/xbox_textures.c#L1334). | Track actual decoded bytes and lifetime separately. Keep [MCC environment shading](../../port/linux/src/mcc_environment_shader_gl.c) and meter coverage in MCC. No change to other loaders. |
| [Preparation](../../port/linux/game/texture_prepare.c) | Sort up to 8,192 Xbox or CE candidates by decreasing cost and fit them within 128 MiB or the smaller configured budget. Estimate both guest and GPU storage. MCC has a separate 512 MiB maximum. [Texture names](../../port/linux/src/xgpu_texture_names.c) come in batches of 64 with 1,024 prepared. A name alone allocates no pixel storage. | Measure resident bytes, skipped uploads, map load and first walk. Clear unused names and scratch on failure or exit. |
| [HUD](../../port/linux/src/hud_hires.c) and [text](../../port/linux/src/text_hires.c) | Decode PNGs ahead, reject impossible placeholders cheaply, reuse upscaled sheets and bound mod pictures. A 2,048² glyph atlas uses padding and a 4,096-entry glyph cache. [Menu art](../../port/linux/src/menu_files.c#L1078) also deletes textures directly. | Test atlas reset, glyph style and scale, controller swaps, title and mod reloads, first frame after changing maps and splits. Account for background decode memory. |
| [Target lookup](../../port/linux/src/d3d8_gl.c#L2547) | Index by physical data address with 256 buckets, four recent lookups, separate shadow slots, framebuffer reuse and scale-dependent eviction. Match formats, dimensions and current backing storage. | Change resolution, AA, shadow size and HDR. Reject stale attachments after replacement. Verify sampling a target through a different Xbox header. |
| [Resolve](../../port/linux/src/d3d8_gl.c#L2847) and [mips](../../port/linux/src/d3d8_gl.c#L5722) | Track writes. Resolve dirty multisample targets on read, match samples across shared depth and colour, compose up to 16 levels only when needed and fill missing mips. WebGL snapshots feedback. ES can blit a level when direct copy is missing. | Check water ripples, mirror plus shared depth, active camouflage and screen copies. Count pixels copied, resolves and repeated reads without intervening writes. |

Start with `test_texture_stage_memo.py`, `test_texture_lookup_filter.py`,
`test_texture_idle.py`, `test_texture_decode_rows.py`, `test_mod_hud_pictures.py`,
`tools/test_texture_prepare.py` and `tools/test_android_ce_texture_cache.py`.

## Lighting, visibility and shadows

Follow the [feature guide](modern_dynamic_shadows.md) alongside these
implementation details. CPU selection, CPU collision visibility, GPU shadow
depth and lens flare visibility answer different questions. Profile them
separately, including when a fallback makes two paths run together.

### Work before the depth passes

| Owner | Optimization and constraint | Measurement |
| --- | --- | --- |
| [Light settings](../../port/linux/game/lighting_config.c), [plasma](../../port/linux/game/plasma_lighting.c), [projectiles](../../port/linux/game/projectile_lighting.c) | Cache preferences until the settings generation changes to avoid locked table scans per draw. Work from render poses and actual identities. Preserve authored attachments and family admission order. Distinguish supplemental flight lights from existing lights. | Submitted, accepted and rejected by family, active poses, lights per view. |
| [Object emitters](../../port/linux/game/object_emitter_lighting.c), [held weapons](../../port/linux/game/held_weapon_lighting.c), [muzzle pulses](../../port/linux/game/muzzle_lighting.c), [model emission](../../port/linux/game/model_emission.inl) | Group flame emission per firing owner, cache map-owned material lookups and evaluate the visible posed parts. Keep shield, projectile, charge, ammo display, vehicle and weapon owner decisions. Successful shots supply identities and time drives the fade. | First shot, sustained fire and end of burst. Check hidden parts, permutations, death, respawn, first person and other players. |
| [Collision](../../port/linux/game/plasma_collision.c) and [models](../../port/linux/game/plasma_collision_models.c) | Batch rays by origin, prune unreachable BSP branches by octant, share origin traversal and process collision models in batches. [Input snapshots](../../port/linux/game/plasma_collision_scene.c) allow stationary reuse. | Ray count and CPU time, stationary light with a moving door, vehicle and ignored owner. |
| [Occlusion fields](../../port/linux/game/plasma_occlusion.c#L441) | Eight 16³ fields, up to 128 submitted identities. One depth ray per cube texel, reconstruct radial cells, reuse stationary targets, reproject moving history and vectorize rows. Changed inputs normally retrace after 12 ms. Invalid history, extent changes or movement over one eighth of the extent can retrace immediately. | Trace versus fade-only updates, overflow, 80 ms admission fade, retention of active lights and reset of the per-view update count. |
| [Volume uploads](../../port/linux/game/plasma_occlusion.c#L673) and [model bindings](../../port/linux/src/plasma_occlusion_gl.c) | Build only consumed textures and compare with the last successful bytes. Three stored images per field cost 384 KiB in total for those copies. Keep world diffuse, specular and model uses distinct. Reuse masks within a view. | Uploads avoided, unchanged frame cost, invalidation on slot changes, owner-only and collision fallback. |

### Depth generation and receivers

| Owner | Optimization and constraint | Failure to catch |
| --- | --- | --- |
| [Classic](../../source/render/render_objects.c#L397) | Choose powers of two by projected diameter up to 1,024. Reduce large blurred targets. Optional reuse budgets 128 entries and 64 MiB. Small projections below 160 pixels can alternate redraws. Reproject every frame and refresh on size, light or continuity change. | Stale shadows when objects return, or a Modern setting changing Classic storage. |
| [Modern selection](../../port/linux/game/modern_shadows.c#L872) | Eight local lights per view. Retain a valid previous light scoring at least 80% of the best. Between 50% and 80% require the same challenger for 100 ms. A strong flash can replace immediately. Share the larger diffuse/specular extent. Limit first-person work to relevant slots. | Flicker when the camera turns, delayed flashes, one player's light entering another view. |
| [Caster conversion](../../port/linux/game/modern_shadows.c#L380) and [depth meshes](../../port/linux/src/modern_shadows_gl.c#L12) | Reuse validated immutable meshes and layouts, skin on the GPU. Source limits include 2,048 meshes, 32 MiB mesh data, 64 nodes, 256 local draw records and 512 for sun batches. Cull with posed bounds and face masks. Keep opaque work ahead of cutouts where depth order is independent. Static sun writes sky eligibility, so equal depths must retain submission order. | Truncated dense scenes, missing limbs, held gear, vehicles, transparent fences or invalid cached poses. An incomplete submission must not publish a complete map. |
| [Material coverage](../../port/linux/game/modern_shadows.c#L521) | Model base alpha and environment bump alpha carry different coverage. Keep UV transforms, authored scroll, threshold 127/255, opacity serials and the ordered 8×8 camouflage mask. | Missing leaves, solid grates, stale scrolling shadows, wrong camouflage fade. Do not use the colour texture as a universal mask. |
| [Cube reuse](../../port/linux/src/modern_shadows_gl.c#L307) | Compare ordered meshes, projections and poses. Reuse safe faces, skip known clears, query hidden cutouts and enclosed lights without blocking. When evidence is incomplete, draw. Keep separate world and first-person caster sets and remember what actually reached the view cube. | Old hands or body in the wrong cube, a stale query suppressing a visible caster, uncovered pixels after moving objects. |
| [View cube copies](../../port/linux/src/modern_shadows_gl.c#L808) | Copy changed regions or contiguous face runs before adding the hidden body. At size 2,048 or larger, a full eligible opaque face with at most 32 common draws and 12,000 triangles can be redrawn instead. | Track copied area versus redraw cost. A single 2,048² D32 face is 16 MiB before read and write traffic. |
| [World and model filtering](../../port/linux/src/modern_shadows_gl.c#L1116) | Reconstruct radial depth, intersect each texel ray with the receiver plane, reorder gathered samples by face, and choose each neighbour independently at seams. Specialize the world search, unroll interior PCSS and loop on models. Hard uses four weighted comparisons. Fast and PCSS search 5 and 13 positions with radii capped at 4 and 8 texels. | Measure zero-radius frequency, seam coverage and filter time. Check both model slots, rejected rays, empty faces and lit surfaces. |
| [Combiner shortcuts](../../port/linux/src/nv2a_psh.c#L705) | Skip proven unlit diffuse contributions, delay eligible specular work, share model detail variants and skip expensive coverage work only under strict alpha and sample conditions. Black additive sprites have an independent early rejection. | Change one combiner input, alpha source, sample count or blend factor and compare to the full operation. |
| [Environment](../../port/linux/src/modern_environment_gl.inl#L606) | Bound per-window projections to 32, scissor swept volumes, reconstruct positions and normals from neighbouring depths and share the snapshot. Preserve stencil ownership and choose a valid BSP sample under MSAA. Reuse the posed family for matching model projections. | Silhouette halos, eye inside the volume, double shading and loss of the Classic fallback after a failed projection. |
| [Sun selection](../../port/linux/game/modern_sun.inl) and [atlases](../../port/linux/src/modern_environment_gl.inl#L944) | Snap projections, keep contact detail stable, include offscreen casters, track near, far and detail BSP tiles separately. Check sky ownership, cutouts and breakables. Reuse empty and unchanged posed batches, allocate detail during preparation and keep near coverage if distant allocation fails. | Rebuilds per tile, invalidation on breakage, scoped and unscoped transitions, edge fade, multiple cameras and BSP switches. |
| [Sun filtering](../../port/linux/src/modern_sun_shader.inl) | Share a blocker search across static and moving layers, stop when the radius cap is certain, use tile-safe gathers and separate edge fetches. Blend overlapping projections. Only remove newly blocked baked light. Preserve the untinted path and model directional terms. | Missing contact detail, light leaking between atlas tiles, ambient or local contributions darkened twice. |
| [Fixtures](../../port/linux/game/modern_spots.inl) and [spot depths](../../port/linux/src/modern_spots_gl.inl) | Prepare bounded emitting patches. Two fixtures cache separate static layers and fit moving crops. Combine reads when uncropped. The flashlight uses one layer alone or the last of five, sharing the light budget unless the extra slot is selected. Update projector uniforms once per view and clear absent masks. | Beams that lose their wearer exclusion, stale layers, repeated baked attenuation, altered projected penumbra after cropping. |
| [Flare visibility](../../port/linux/src/d3d8_gl.c#L8908) and [consumer](../../source/rasterizer/rasterizer_lights.c#L370) | Desktop uses individual queries through six candidates and can batch above six into independent counters. Three batches, 4,096 slots, fenced readback, test numbers and sample normalization avoid stalls and stale counts. AMD's proprietary GL path reads individual queries on the CPU. ES uses counter snapshots where available or coarser queries. | Compare 6 → 7 → 6, partial visibility, reused slots and delayed results. Record fallback and batch counts, including unavailable queries. |

[Map preparation](../../port/linux/src/modern_shadows_gl.c#L1018) tries to allocate
the eight primary cubes up front through 1,024. Larger cubes and first-person
copies are allocated on demand. Regular coverage takes priority over extra
detail. Loading updates restore the game's framebuffer.

Mode and filter are selected when a gameplay map loads. Restart invalidates
geometry and saved depths while retaining prepared sun resources. A BSP
change or broken surface invalidates affected static data. Unload must clear
selection, mesh and texture ownership. [AMD detection](../../port/linux/game/modern_shadows.c#L144)
uses the active GL renderer and preserves the saved Soft choice while using
Hard. See the [Radeon case](renderer_validation.md#radeon-soft-shadows).

Start with `test_shadow_map_reuse.py`, `test_modern_shadows.py`,
`test_environment_shadows.py`, `test_lighting_menu.py`, `test_plasma_occlusion.py`,
`test_plasma_collision_scene.py`, `test_plasma_model_shader.py`,
`test_lens_flare_occlusion.py` and `test_visibility_readback.py`. The
emitter and collision suites exercise individual families. They do not
establish shader output on any GPU.

## Display, scheduling and remaining platform work

| Path | Existing behaviour to retain or remeasure |
| --- | --- |
| [Screen policy](../../port/linux/src/d3d8_gl.c#L107) | Logical 480 lines, variable width up to 1,920 logical units, view-centred UI, mouse mapping and separate render scale. Model detail and draw distance affect submitted work. Preserve interpolation and direct camera timing. |
| [Raster state](../../port/linux/src/d3d8_gl.c#L6390) | D3D top-left origin and zero-to-one depth. Desktop uses clip control, ES adjusts the vertex output. Reversed main depth changes clears, comparisons, depth range and offsets together. Modern depth passes use their own convention. Preserve stencil masks, blend and destination alpha. |
| [MSAA](../../port/linux/src/d3d8_gl.c#L3020) | Support 2, 4 and 8 samples subject to capability. Preserve individual depth and stencil samples for receivers, alpha-tested sample masks and sample-count correction for visibility. Screen-space FXAA and three-pass SMAA are independent paths. SSAA doubles both axes. GLES substitutes FXAA for SMAA and disables SSAA. |
| [Post-processing](../../port/linux/src/xgpu_post.c#L954) | Cache programs and failed sets, share scratch by size and format. Extract bloom at quarter dimensions with a further fourfold reduction for the wide blur. Consume the material mask once per view, clear unused areas and keep HUD edges sharp. Match SDR and HDR extraction, exposure curves and calibration. |
| [Back buffer](../../port/linux/src/d3d8_gl.c#L645) | RGBA8 ordinarily, normalized RGBA16 for desktop 10-bit or dithering in SDR, RGBA16F for HDR. Distinguish internal blending from output depth. Preserve alpha, static dither, PNG capture before output conversion, floating window fallback, black borders and front-buffer loading updates. |
| [Driver startup](../../port/linux/src/driver_threading.c) and [draw flush](../../port/linux/src/d3d8_gl.c#L6596) | Desktop requests NVIDIA GL threading by default with startup-scoped policy. Mesa Intel gets a flush every three draws by default to avoid known hangs. Keep both on the GL side. Never infer that Vulkan needs the same stalls. |
| [Platform swap](../../port/linux/src/sdl_platform.c#L1791) | Focus and V-sync, audio around blocking swaps, frame cap, event pumping and minimized windows affect timing. Desktop fences limit frames in flight to 3 by default, configurable from 1 to 8 or 0 for driver control. [Emulated vertical blanks](../../port/linux/src/d3d8_gl.c#L2390) have their own 60 Hz clock. |
| [Android](../../port/android/host/host_gl.c) and [web](../../port/web/src/web_gl_host.c) | The Android host maps available ranges without discard, falling back to subdata. GLES mirror uploads use the direct write path only for unused pages after any pending segment copy has aged out of the ring. Preserve fence failure handling. WebGL runs in a worker. Android excludes enhanced dynamic lighting. Both GLES paths exclude Modern depth maps. Keep their current feature sets as separate baselines. |
| [Synchronization](../../port/linux/src/d3d8_gl.c#L4156) | Busy returns false and inserted callbacks run immediately. Kicking flushes GL commands. Debug null rendering and dedicated servers must continue operating without a graphics device. A callback is not evidence that the GPU has finished. |

### Review the evidence

- `03aa35e14` and `254fe4127` document why a large flare pass and six
  tests take different paths. Reproduce both sides of the threshold.
- `f24d70cfe`, `cdba05968` and `d16b99f1c` describe shadow work avoided,
  shader specialization and loading progress. Compare cold and warm runs.
- `41f21cef7` records the Radeon fallback. Its simulated identifiers test
  policy only. `78e37ab7f`, `04867ef46` and `c737af7fe` cover stream
  rotation, allocation failure and GLES fence ordering.
- `ab92d6db0`, `39604a9dc` and `e601d70a1` are reverts. Treat the current
  page tracking, colour conversion and palette checks as the baseline.
- See `test_color_depth.py`, `test_dithering.py`, `test_present_framebuffer.py`,
  `tools/test_driver_threading.py` and `tools/test_flashlight_shader.py`.
  The last suite submits synthetic shadow inputs to a real desktop GL context.

The remaining unknowns are the cost of each pass under combat, the number of
distinct pipelines at real map loads, the actual high-water marks for dynamic
buffers and shadow storage, and device-specific correctness. The
[measurement protocol](renderer_validation.md) records these before a default
change.
