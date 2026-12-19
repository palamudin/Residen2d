# Resident2d

**Resident2d** is a browser 2D benchmark and the sibling of **[Resident3d](https://github.com/palamudin/Resident3d)**. One deterministic scene of orbiting, spinning, pulsing squares is drawn by 16 graded versions in 5 groups: Canvas 2D and PixiJS v8, raw WebGPU fed by C/wasm SIMD, GPU-resident compute with culling, Ultra2d (front-to-back early-z without Hi-Z) and Raster2d (a compute rasterizer whose 32-bit pixels hold the winning sprite's index, shaded with Matter Lab materials). Every version and option is explained on the page, and `window.__bench.describe()` returns the same as JSON, so people and agents can read the results.

| | |
|---|---|
| Open | `dist/index.html` (one self-contained file), or `python3 serve.py 8091` → `http://localhost:8091/` |
| Build | `sh build.sh` (clang with the wasm32 target, python3) |
| Source | `src/index.html`, `src/sim2d.c`, `src/materials/` |
| Agents | [`AGENTS.md`](AGENTS.md) |
| Reference | `reference/Resident3d`, a git submodule pinned to the sibling repository: Resident3d's techniques and Matter Lab Studio feed Resident2d's tech palette. Clone with `git clone --recurse-submodules`. |

## The 3D savings, applied in 2D

Resident2d takes each saving from Resident3d and asks what it becomes for flat sprites. The key difference: **in 2D the draw order is known up front.** A sprite with a higher index is always on top, in every version from Canvas 2D to the compute rasterizer, so the depth of a sprite *is* its index. That makes several 3D techniques simpler and some stronger:

- **Occlusion culling needs no Hi-Z pyramid.** Ultra2d walks the sprites from the top index down and compacts the visible ones without reordering them (count, scan, scatter), so its indirect draw runs exactly front to back, and plain hardware early-z rejects every hidden pixel. No second phase, no sort. The depth buffer holds the index as an f32, exact up to 2^24, so Ultra2d stops at 16M sprites; Raster2d's integer keys go to 256M.
- **The compute rasterizer needs no 64-bit atomics.** Resident3d packs depth and colour into 64 bits (or quantizes both into 32). Raster2d stores only `index + 1` per pixel: `atomicMax` keeps the highest index, which is exactly painter's order, and the colour is recomputed from the index at the end. 32 bits are exact, so it is identical on every WebGPU GPU.
- **Early-z is not worth it.** In 3D it skips 64-bit writes. In 2D the write is one 32-bit `atomicMax`, and reading the pixel first costs about as much (on D3D12 an `atomicLoad` is itself an atomic): the first RTX 4090 run measured 10.3 ms GPU without early-z against 14.9 ms with it. Raster2d drops it; Raster2d + EZ (`raster_ez`) keeps it as an ablation.
- **Big sprites need no merge pass.** Sprites over 64 px² go to the triangle hardware, and its fragment shader does the same `atomicMax` into the same pixel buffer.
- **Materials cost one shade per screen pixel.** Because each Raster2d pixel holds the top sprite's index, it is a visibility buffer: Raster2d + Matter (`raster_mat`) rebuilds the pixel's place on its sprite and shades it with real materials baked by [Matter Lab Studio](https://github.com/palamudin/Resident3d/tree/main/benchmarks/matter-lab), pinned here in `reference/Resident3d` (granite, basalt, porphyry, lava: colour, normals, roughness, glow). Hidden sprites are never shaded, so the material cost does not grow with the sprite count.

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

Best version of each Resident2d group:

- **1. Canvas 2D & PixiJS Baselines**: Pixi + C (`pxc`, D+★). The browser's 2D canvas and the PixiJS engine. The CPU moves every sprite and the engine packs and uploads every sprite every frame.
- **2. Raw WebGPU + CPU Sim**: C/wasm 8B (`gc8`, C+★). No engine. The CPU moves the sprites (JavaScript or C/wasm) and uploads a 16 or 8-byte record per sprite every frame.
- **3. GPU-Resident & Hybrid**: Hybrid + Cull (`hybrid`, B+★). The sprites live and move in GPU memory. The CPU sends a 320-byte command packet per frame.
- **4. Resident Ultra2d**: Ultra2d (`ultra`, A★). Created on the GPU and never uploaded. Visible sprites are drawn front to back so hidden pixels are never coloured.
- **5. Resident Raster2d**: Raster2d (`raster`, S★). Small sprites skip triangles: a compute shader writes their pixels, and each pixel keeps the top sprite's index. Up to 256M sprites.

Grades for Resident2d follow the measured Resident3d ladder and are provisional until 2D runs on real GPUs are in; the full versions table, hooks and result fields are in [`AGENTS.md`](AGENTS.md#resident2d-in-detail). Headless (SwiftShader, CPU-emulated GPU, so correctness only): all 15 versions render the same scene; the hardware-triangle versions agree with Raster2d on 97 to 99% of covered pixels at 100k sprites in the default view (the rest are sprite edges, where the hardware's edge rule and the compute test disagree, and the 16-bit angle of the record versions), and Ultra2d agrees with Raster2d on 99.96% when zoomed in. Canvas 2D anti-aliases its edges, so it matches only in shape. Raster2d renders 16M sprites in one frame there.

![Resident2d Raster2d, 1M sprites, Zoom In camera](assets/resident2d-zoom.png)

*Raster2d, 1,000,000 sprites, Zoom In camera (headless render). Default view and zoomed views of every version can be rendered the same way with `__bench.snap()`.*

### Stacked 3D view (sprite stacking)

The **Stacked 3D** button (`__bench.stacked(true)`) shows the same scene as sprite stacks: every sprite becomes 8 slices on a tilted plane (y squashed by 0.62), each slice lifted 0.42 half-sizes above the one below and tapered toward the top. Draw order becomes base screen depth (nearer in front), then slice. Raster2d keeps a 32-bit `atomicMax`: key = 21-bit depth | 4-bit slice | 7-bit colour code (the 96 colours of `colorOf`), so the order stays exact and the resolve rebuilds the colour from the key; big slices go to hardware quads (`rasterStackHwWGSL`) with the same key. Canvas 2D sorts the on-screen sprites by the same key every frame. Constants: `STACK` and `STACK_WGSL` in `src/index.html`. So far it runs in `canvas`, `raster`, `raster_ez` and `raster_allsw`; the other versions report "top-down only so far".

## License

MIT, see [LICENSE](LICENSE).
