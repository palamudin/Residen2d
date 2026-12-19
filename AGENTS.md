# AGENTS.md

Entry point for coding agents (and for people who like a short map). For results and the reasoning behind each technique, see [README.md](README.md).

## What this is

**Resident2d** is a browser 2D benchmark: one deterministic scene of orbiting, spinning, pulsing squares drawn by **16 graded versions in 5 groups**, from Canvas 2D and PixiJS to a WebGPU compute rasterizer with per-pixel materials. It takes each saving of its sibling **[Resident3d](https://github.com/palamudin/Resident3d)** (cubes, against Three.js) and asks what it becomes for flat sprites. Everything runs in one self-contained HTML page.

Resident3d is the hard reference: it is pinned here as the git submodule `reference/Resident3d` (clone with `--recurse-submodules`, or run `git submodule update --init`). New techniques developed there (Raster, Ultra, Matter Lab Studio) are the source of Resident2d's tech palette: read them there, port them here, and record the port in the "3D → 2D" map (`MAP_3D_2D`).

## Where things are

| Path | What it is |
|---|---|
| `src/index.html` | The whole app: UI, version catalog (`MODES` and the help arrays), JS and WGSL for every version, benchmark runner, exports, test hooks. Edit this, then build. |
| `src/sim2d.c` | Freestanding C compiled to WebAssembly (SIMD128): sprite stepping (`step16`, `step8` packing), the gameplay director and its 320 B command packet. |
| `src/materials/` | The Raster2d + Matter material atlas: `albedo.webp` (basecolor + roughness), `normal.webp` (normal + occlusion), `emission.webp`, 4 layers of 256 px (granite, basalt, porphyry, lava). `make.py` re-bakes them with Matter Lab's `bake.cjs` from `reference/Resident3d` (Node.js 22+, Pillow). |
| `build.sh` | `clang` → `dist/sim2d.wasm`, then inlines it and the material atlas as base64 into `dist/index.html`. |
| `dist/index.html` | The built page (committed, so it can be opened or published without building). |
| `serve.py` | Serves `dist/` on localhost with COOP/COEP headers. |
| `reference/Resident3d` | Git submodule: the sibling repository at a pinned commit. Read-only here. |
| `assets/` | Images for the README. |

Build: `sh build.sh` (needs clang with the wasm32 target and python3). Run: `python3 serve.py 8091` and open `http://localhost:8091/`, or open `dist/index.html` directly.

## Resident2d in detail

The 2D twin of Resident3d: one deterministic scene of N spinning, pulsing squares orbiting a central mass in a disk of radius 1, drawn by **16 versions in 5 groups**. Open `dist/index.html` (served at `/` by `serve.py`). Same conventions as Resident3d: `const MODES` in `src/index.html` is the source of truth, followed by `TIERS`, `GRADES`, `GRADE_NOTE`, `HUD_HELP`, `OPTIONS_HELP`, `GLOSSARY`, `MAP_3D_2D` (the "3D → 2D" table), `RESULT_FIELDS`, `AGENT_NOTE`, `HOOKS`; the page and `__bench.describe()` render from them, and the tables below are copies of `describe()`.

The rule that makes it work: **draw order = sprite index** (a higher index is on top) in every version. Hardware versions write depth `(i + 1) / 2^24` with compare `greater` (exact up to 16M); Raster2d keeps `atomicMax(pixel, i + 1)`; Canvas 2D and PixiJS draw in index order.

### Map of `src/index.html`

- Scene: `SCENE` constants, `hash2d` / `colorOf` (JS), `init()` / `step16()` / `step8()` in `src/sim2d.c`, `stepJS` (JS twin), and in WGSL `COMMON_WGSL` (`hash2d`, `sizeOf`, `angleOf`, `scaleOf`, `colorOf`, `depthOf`, `advance()`, `onScreen`, `place`), `GEN_WGSL` (GPU-made scene).
- Versions: `canvasPath`, `pixiPath` (group 1; PixiJS 8.24.0 from cdn.jsdelivr.net via the import map), `cpuGpuPath` (group 2; `REC16_WGSL`, `REC8_WGSL`), `residentPath` (group 3; `groupThreeWGSL`, `INST_WGSL`), `ultraPath` (group 4; `ultraCullWGSL`, `ULTRA_DRAW_WGSL`, `ULTRA_BLEND_WGSL`), `rasterPath` (group 5; `rasterWGSL`, `RASTER_CLEAR_WGSL`, `rasterHwWGSL`, `RASTER_RESOLVE_WGSL`, and for `raster_mat` `RASTER_MAT_WGSL` + `getMaterials`).
- Caps: `capOf` (Canvas 2D 100k, Pixi Sprites 250k, CPU versions 1M, GPU-made `GPU_BIND / 8`, and `DEPTH_MAX` = 2^24 − 1 for Ultra2d and Ultra2d − F2B, whose depth keys are exact f32 integers only that far), `COUNTS`, `SWEEP_COUNTS`, `INLINE_MAX` (64 px²: the Raster2d hardware hand-off).
- Runner and UI: `setMode`, `frame`, `measureMode`, `runSuite`, `drawResults`, `reportMarkdown`, `describe`, `window.__bench`.

### 3D → 2D

| Saving | Resident3d (cubes) | Resident2d (sprites) | Versions |
|---|---|---|---|
| **Compiled math** | C/wasm SIMD128 moves 4 cubes per instruction instead of JavaScript. | The same: C/wasm moves 4 sprites per instruction. | `pxc, gc` |
| **Smaller records** | 64 B matrix → 32 B → 16 B (f16 + snorm16) per cube per frame. | 16 B → 8 B (snorm16 position, unorm16 angle and size). PixiJS uploads about 48 to 80 B per sprite. | `gc8` |
| **GPU-resident state** | Cubes live in GPU memory; the CPU sends a 384 B packet. | The same, with a 320 B packet (no frustum planes, just a view rectangle). | `gpu` |
| **Culling + indirect draw** | Frustum culling with workgroup compaction and drawIndexedIndirect. | Viewport culling with the same compaction and drawIndirect. | `hybrid` |
| **Occlusion culling** | Two-phase Hi-Z: draw last frame's visible cubes, build a depth pyramid, test the rest. | Gets simpler: the draw order is the depth (the index), so walking the sprites from the top index down, with an order-preserving compaction, draws exactly front to back and plain early-z rejects hidden pixels. No pyramid, no second phase, no sort. | `ultra vs ultra_b2f` |
| **Fewer vertices** | A cube drawn as a 7-vertex hexagon instead of a 24-vertex box. | Already minimal: a square is a 4-vertex strip with no index buffer. The 2D saving here is dropping blending for a depth test. | `ultra vs ultra_blend` |
| **Procedural attributes** | 24 B of moving state; size, spin, axis and colour from a hash. | 16 B of moving state (position, velocity); size, spin, phase and colour from a hash. | `ultra, raster` |
| **Compute rasterizer** | 64-bit atomicMax packs exact depth and colour; 32-bit fallback quantizes both. | Gets stronger: 32 bits hold the top sprite's index, which is exact painter's order. Colour is recomputed from the index at the end. No optional feature, identical on every GPU. | `raster` |
| **Early-z in the rasterizer** | A separate per-pixel depth hint buffer skips 64-bit writes behind nearer cubes. | Dropped: the write is one 32-bit atomicMax, and reading the pixel first costs about as much (on the RTX 4090, 10.3 ms without early-z against 14.9 ms with). Kept as an ablation. | `raster vs raster_ez` |
| **Big shapes to hardware** | Cooperative pass for mid-size cubes; big ones drawn as hexagons and merged by a resolve pass. | Big sprites go to triangles whose fragment shader does the same atomicMax into the same buffer: no merge. | `raster vs raster_allsw` |
| **Per-pixel materials** | Raster resolves the colour already packed in each pixel. | Pixels hold the sprite index, so the resolve is a visibility buffer: Matter Lab materials (colour, normals, roughness, glow) are shaded once per screen pixel, never for hidden sprites. | `raster vs raster_mat` |

### Versions

- **1. Canvas 2D & PixiJS Baselines**: Pixi + C (`pxc`, D+★). The browser's 2D canvas and the PixiJS engine. The CPU moves every sprite and the engine packs and uploads every sprite every frame.
- **2. Raw WebGPU + CPU Sim**: C/wasm 8B (`gc8`, C+★). No engine. The CPU moves the sprites (JavaScript or C/wasm) and uploads a 16 or 8-byte record per sprite every frame.
- **3. GPU-Resident & Hybrid**: Hybrid + Cull (`hybrid`, B+★). The sprites live and move in GPU memory. The CPU sends a 320-byte command packet per frame.
- **4. Resident Ultra2d**: Ultra2d (`ultra`, A★). Created on the GPU and never uploaded. Visible sprites are drawn front to back so hidden pixels are never coloured.
- **5. Resident Raster2d**: Raster2d (`raster`, S★). Small sprites skip triangles: a compute shader writes their pixels, and each pixel keeps the top sprite's index. Up to 256M sprites.

| Grade | Group | Button | `id` | What it does | Why this grade |
|:---:|---|---|---|---|---|
| **F** | 1. Canvas 2D & PixiJS Baselines | Canvas 2D | `canvas` | The browser's built-in 2D canvas, the usual way: JavaScript moves every sprite, then sets a transform and fills a rectangle for each one. | Slowest: one drawing call per sprite, all on the CPU. Capped at 100k sprites to keep the browser responsive. |
| **E** | 1. Canvas 2D & PixiJS Baselines | Pixi Sprites | `pxsprite` | PixiJS the usual way: one Sprite object per sprite in a scene graph. JavaScript moves every sprite and PixiJS walks the scene and batches the sprites into draw calls every frame. | PixiJS batches well, but every sprite is a JavaScript object whose transform the engine rebuilds every frame. Capped at 250k sprites. Needs: PixiJS from cdn.jsdelivr.net. |
| **D** | 1. Canvas 2D & PixiJS Baselines | Pixi Particles | `pxpart` | PixiJS's fast path for many sprites: a ParticleContainer of light Particle objects. JavaScript still moves every sprite; PixiJS packs only the properties that change. | Best-practice PixiJS: no scene graph per sprite. JavaScript math and the per-frame upload remain. Needs: PixiJS from cdn.jsdelivr.net. |
| **D+★** | 1. Canvas 2D & PixiJS Baselines | Pixi + C | `pxc` | The same ParticleContainer, but C compiled to WebAssembly moves the sprites (SIMD: 4 sprites per instruction). JavaScript only copies the results into the particles. | Best of group 1: the fair engine baseline, with C doing the math. PixiJS still repacks and uploads every sprite every frame. Needs: PixiJS from cdn.jsdelivr.net. |
| **D-** | 2. Raw WebGPU + CPU Sim | JS Sim | `gjs` | No engine: raw WebGPU draws each sprite from a compact 16-byte record, but JavaScript still moves every sprite. | A third of PixiJS's per-sprite upload, but the JavaScript math dominates. Needs: WebGPU. |
| **C** | 2. Raw WebGPU + CPU Sim | C/wasm 16B | `gc` | Raw WebGPU fed by the C/wasm SIMD simulation: 16 bytes per sprite uploaded every frame. | Fast CPU math and a small upload; one CPU core still moves every sprite. Needs: WebGPU. |
| **C+★** | 2. Raw WebGPU + CPU Sim | C/wasm 8B | `gc8` | Like C/wasm 16B, but each sprite is packed into 8 bytes: 16-bit position, angle and size. Half the upload. | Best of group 2: half the upload of C/wasm 16B for a few SIMD instructions of packing. Every sprite still crosses to the GPU every frame. Needs: WebGPU. |
| **B** | 3. GPU-Resident & Hybrid | Compute 0-Copy | `gpu` | The sprites live in GPU memory and a compute shader moves them. The CPU sends only a 320-byte command packet per frame. | CPU cost falls to a fraction of a millisecond, but every sprite is still drawn, even off-screen ones. Needs: WebGPU. |
| **B+★** | 3. GPU-Resident & Hybrid | Hybrid + Cull | `hybrid` | Compute 0-Copy plus culling: the compute shader also drops sprites outside the view and draws the rest with one indirect draw. C/wasm still runs the gameplay. | Best of group 3: the same tiny CPU cost, and off-screen sprites cost nothing to draw. Needs: WebGPU. |
| **A★** | 4. Resident Ultra2d | Ultra2d | `ultra` | Everything on the GPU from the start: no sprite data is ever uploaded. Visible sprites are drawn front to back, so the depth test throws away the hidden pixels before they are coloured. Stores only position and velocity; size, spin and colour are recomputed. | Best of group 4: no upload ever, a 4-byte index per visible sprite instead of a 16-byte record, and almost no overdraw in a dense disk. Needs: WebGPU. |
| **A-** | 4. Resident Ultra2d | Ultra2d − F2B | `ultra_b2f` | Ultra2d drawing in the natural order, back to front: every sprite's pixels are coloured, then painted over by the ones in front. | Ablation: the gap to Ultra2d is what front-to-back early-z buys. It grows with overlap (more sprites per pixel). Needs: WebGPU. |
| **A-** | 4. Resident Ultra2d | Ultra2d Blend | `ultra_blend` | Ultra2d drawn the way 2D engines draw: every sprite back to front, in order, with alpha blending and no depth buffer. | Ablation: the gap to Ultra2d is what swapping blending for a depth test buys. Blending reads and writes every covered pixel of every sprite. Needs: WebGPU. |
| **S★** | 5. Resident Raster2d | Raster2d | `raster` | Small sprites skip the triangle hardware: a compute shader works out their pixels itself, and each pixel keeps the index of the top sprite with one 32-bit atomic. The colour is looked up from that index at the end. Only big sprites use triangles. | Expected best overall: one pass, 16 B per sprite, and a sprite of a few pixels costs a few atomics instead of two triangles. Works on every WebGPU GPU: no 64-bit atomics needed. No early-z: in 2D it costs more than it saves (see Raster2d + EZ). Needs: WebGPU. |
| **A+** | 5. Resident Raster2d | Raster2d + EZ | `raster_ez` | Raster2d with an early-z check: each pixel is read first, and the atomic write is skipped where a sprite in front already owns it. | Ablation: was the default until the first RTX 4090 run (10.3 ms GPU without early-z, 14.9 ms with). In 3D, early-z saves a 64-bit write; in 2D the write is one 32-bit atomicMax, and the read before it costs about as much (on D3D12 an atomicLoad is itself an atomic). It can only pay with heavy overlap, as when zoomed in. Needs: WebGPU. |
| **A+** | 5. Resident Raster2d | Raster2d − HW | `raster_allsw` | Raster2d drawing every sprite in the compute shader, however big, with no hand-off of big sprites to the triangle hardware. | Ablation: the same as Raster2d in the default view (every sprite is small); zoomed in, one thread per big sprite stalls its neighbours, and the gap is what the hardware hand-off buys. Needs: WebGPU. |
| **S-** | 5. Resident Raster2d | Raster2d + Matter | `raster_mat` | Raster2d, then every screen pixel is shaded with a real material baked by Matter Lab Studio (granite, basalt, porphyry or glowing lava): colour, surface bumps, roughness and glow, lit by a moving light. Each pixel already knows which sprite won it, so the material is worked out once per screen pixel, never for hidden sprites. | Raster2d plus a fixed cost per screen pixel: the gap to Raster2d should stay flat as the sprite count grows (1M or 256M sprites cost the same to shade). Needs: WebGPU. |

### Stacked 3D view (sprite stacking)

The **Stacked 3D** button (`__bench.stacked(true)`) shows the same scene as sprite stacks: every sprite becomes 8 slices on a tilted plane (y squashed by 0.62), each slice lifted 0.42 half-sizes above the one below and tapered toward the top. Draw order becomes base screen depth (nearer in front), then slice. Raster2d keeps a 32-bit `atomicMax`: key = 21-bit depth | 4-bit slice | 7-bit colour code (the 96 colours of `colorOf`), so the order stays exact and the resolve rebuilds the colour from the key; big slices go to hardware quads (`rasterStackHwWGSL`) with the same key. Canvas 2D sorts the on-screen sprites by the same key every frame. Constants: `STACK` and `STACK_WGSL` in `src/index.html`. So far it runs in `canvas`, `raster`, `raster_ez` and `raster_allsw`; the other versions report "top-down only so far".

### Hooks: `window.__bench`

| `window.__bench.` | What it does |
|---|---|
| `ready` | a promise that resolves once the page has started (WebGPU device, first version) |
| `describe()` | everything this page explains, as JSON |
| `modes()` | every version with whether it runs on this device |
| `explain(idOrTerm)` | one version (by id) or one term, option or live-panel field (by name), in plain words |
| `count(n)` | choose the object count (one of the Objects options); true if accepted |
| `setMode(id)` | switch to a version; resolves true once it renders |
| `bench()` | run the suite chosen in the page; results then in results |
| `results` | the last finished run, with fields explained (same as Copy JSON) |
| `report()` | the last run as the Markdown report |
| `info()` | device features and limits as granted, sprite ceilings |
| `debug()` | the active version's latest GPU stats: drawn, hardware sprites, GPU ms, and for Raster2d versions `gpuPasses` (GPU ms per pass: raster, hardware, resolve or materials) |
| `snap(type)` | read back the current frame as a data URL |
| `pause(on)` | freeze the animation (render the identical frame in two versions) |
| `zoom(on)` | the Zoom In camera |
| `camera({x, y, zoom})` | manual camera; the disk has radius 1 and zoom 1 fits it |
| `pulse()` | a C/wasm shockwave |

Playwright: serve with `python3 serve.py 8091`, open `http://localhost:8091/`, and `await __bench.ready` first. `pause(true)` freezes the scene so `snap()` frames of two versions can be diffed. Headless, PixiJS needs cdn.jsdelivr.net (route it to a local `pixi.js@8.24.0/dist/pixi.min.mjs` if the host is blocked); without it the three PixiJS versions show as skipped with the reason.

### Result rows

| Field | Meaning |
|---|---|
| `id` | stable version id |
| `name` | version name |
| `grade` | expected speed class of the technique, S fastest to F slowest |
| `best` | true for the best version of its group |
| `group` | group id (base, cpu, gpu, ultra, raster) |
| `plain` | what the version does, in plain words |
| `skipped` | why the version did not run at this count |
| `frames` | frames measured |
| `fps` | frames shown per second (capped by the display refresh) |
| `frameP50` | median time between frames, ms |
| `frameP95` | 95th-percentile time between frames, ms |
| `cpu` | CPU ms per frame (sim + sync + render) |
| `cpuP50` | median CPU ms per frame |
| `cpuP95` | 95th-percentile CPU ms per frame |
| `sim` | CPU ms moving the sprites |
| `sync` | CPU ms handing data to the GPU |
| `render` | CPU ms recording and submitting draw commands |
| `gpu` | GPU ms per frame from timestamp queries (null where unavailable) |
| `uploadMB` | MiB sent CPU to GPU per frame (engines: estimated from their vertex format) |
| `uploadGBs` | GB/s that upload needs at the measured fps |
| `drawn` | sprites drawn after culling (hybrid and GPU-created versions) |
| `hardware` | Raster2d: big sprites handed to the hardware triangle rasterizer |
| `gpuPasses` | Raster2d versions: GPU ms per pass ({ raster: clear + move + small-sprite compute raster, hardware: big sprites as triangles, resolve or materials: indices to colours }), null elsewhere |
| `earlyZ` | Raster2d early-z on or off (on only in Raster2d + EZ) |
| `bodyBytes` | bytes of state stored per sprite on the GPU |
| `count` | sprites in the scene |

### Rules

- Scene constants and formulas live in four places that must agree: `SCENE` + `stepJS` (JS), `src/sim2d.c`, `COMMON_WGSL` + `GEN_WGSL`. Change all four, then diff `snap()` frames.
- Draw order is the index everywhere. Ultra2d's compaction preserves it (`ultraCullWGSL`: `count` → one-workgroup `scan` → `scatter` by rank), so its front-to-back claim is exact; Hybrid's atomic compaction does not, which is fine because it relies on the depth test only. Ultra2d Blend draws all N in order because blending needs exact order.
- The size pulse uses `|p|` after the move, unsoftened, in every version (`step16`/`step8`, `stepJS`, `scaleOf(i, p)` in WGSL).
- `reference/Resident3d` is a read-only pin of the sibling repository: never edit it here. Move the pin on purpose (`git -C reference/Resident3d fetch && git -C reference/Resident3d checkout <commit>`, then commit the new pointer), rebuild the material atlas if Matter Lab changed, and note what was carried over.
- Grades are provisional (taken from the Resident3d ladder) until real-GPU 2D runs are recorded; then update `grade` / `why` and these tables together.

