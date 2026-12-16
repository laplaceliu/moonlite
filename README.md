# MoonLite Game Engine

**MoonLite** is a C++23 + Luau + WebGPU 3D-first game engine designed for single-core dual-target execution (Native Desktop & WebAssembly/WebGPU).

## Architecture

- `engine/core` — 4-tier memory subsystem (Persistent, Level Arena, Frame Linear, 16KB/64B SlabPool), `std::expected` error handling, 3D math (`perspective_zo`/`ortho_zo`), full BLAKE3-256 & keyed BLAKE3-256 MAC (`blake3_keyed_256`), `JobSystem`, `TaskGraph` (non-Asyncify state machine), `FixedStepLoop`, and RTTI-free double-buffered `EventBus`.
- `engine/ecs` — Archetype SoA ECS with 16KB/64B chunks, 32-bit algebraic `EntityId` (20-bit index + 12-bit generation with permanent slot quarantine after 4095 reuses), segmented deferred `CommandQueue`, reusable-scratch `TransformSystem`, and bulk C++ `MovementSystem::integrate_velocities`.
- `engine/vfs` — Virtual File System with `.gpak` streaming (`ChunkCompression::Zstd` via Zstd 1.5.7, `GpakStreamSession` Essential-first + byte-range streaming), `BootManifest`, BLAKE3-256 verification, hot-reload overlay, full `Hash256` LRU cache, and `OpfsCacheBridge`.
- `engine/script_luau` — Sandboxed Luau VM (`-fno-exceptions -fno-rtti`, `LUA_USE_LONGJMP=1`), registry-driven C++/`.d.luau` bindings (`IScriptEngineBridge` covering ECS/Transform buffers, `raycast_batch`, `overlap_sphere`, `add_rigidbody`/`apply_impulse`/`set_velocity`/`poll_collisions`, `create_mesh`/`create_audio_emitter` handles, camera/listener, input, UI, animation), `MLSG` keyed BLAKE3 bytecode signatures, manifest-driven Capability Objects (`cloud_save`, `leaderboard`, `iap`, `multiplayer`), `string.rep`/`table.sort` DoS guards, and isolated `ModVmPool` (`119 KB` Brotli standalone probe).
- `engine/rhi_webgpu` — Standardized `webgpu.h` RHI (`wgpu-native` on Desktop, `emdawnwebgpu` on WebAssembly, `maxBindGroups = 4`, compressed texture feature detection, adaptive resolution scaling, CPU descriptor retention with opt-out `retain_cpu_copy`, time-sliced `RhiUploadQueue`, `device.lost` recovery) and `RenderGraph` with dead-pass culling & transient resource aliasing.
- `engine/render` — Full 7-pass Slang-to-WGSL pipeline (`depth_prepass.slang`, `hiz_downsample.slang`, race-free multi-workgroup `gpu_cull.slang`, `cluster_light.slang`, 4-cascade CSM shadow atlas, `pbr_forward.slang` with KTX2/IBL/BRDF LUT, per-instance GPU skinning & back-to-front transparent pass, `skybox.slang` equirectangular IBL skybox, `post_fx.slang` GTAO+Bloom+SSR+ACES, `ui_overlay.slang` MSDF text, `object_id_pick.slang` GPU picking), `OutdoorWorldRenderer` (CDLOD continuous-LOD terrain `gpu_terrain.slang`, GPU-driven foliage frustum/LOD culling + Indirect Draw `gpu_foliage_cull/render.slang`, Gerstner/caustics/foam/wake water `gpu_water.slang`, physical Rayleigh/Mie sky + 3D volumetric clouds raymarching + God Rays `gpu_atmosphere_clouds.slang`, GPU Verlet cloth `gpu_cloth_sim/render.slang`), `FontAtlas` (`stb_truetype`), `.mesh` quantized asset format, and mipmapped Zstd `.ktx2`. **Automatic software-rasterizer fallback tier** (SwiftShader/llvmpipe/WARP): lite PBR/PostFX/terrain/water shaders, reduced scene + swapchain resolution, CPU frustum culling, batched transparents, single-command-buffer frame submission, CPU particle integration and an embedded 12 KB ASCII fallback UI font for wasm — keeps all showcase samples at 60 FPS on CPU WebGPU while hardware GPUs keep the full pipeline.
- `engine/ui` — Interactive anchor-based `UiContext` (Panel, Label, Button, Checkbox, Slider, ProgressBar with real mouse hit-testing) flushing into the 2D UI overlay pass.
- `engine/physics` — 3D `PhysicsWorld`, `CharacterVirtual`, `MeshShape`/`ConvexHullShape`, sensor triggers, force/impulse APIs, thread-safe `ContactListener` collision events (`Enter`/`Stay`/`Exit`), and batch raycast/overlap/sweep APIs backed by real `JoltPhysics v5.3.0`.
- `engine/anim` — `.anim` compressed quaternion curves, skeletal pose evaluator, and `AnimatorStateMachine` (named states, crossfade blending, root motion delta extraction, keyframe event callbacks).
- `engine/audio` — Lock-free SPSC ring buffer mixer, real WebAudio `AudioWorklet` PCM streaming (`EM_JS`), `AudioBus` routing (`Master`/`Sfx`/`Bgm`/`Voice` volume & mute), PCM16 WAV codec (`AudioClipAsset`), `play_one_shot`, 4:1 IMA-ADPCM `AudioStreamDecoder`, 3D cone attenuation, and reverb bus.
- `engine/platform` & `engine/runtime` — `PlatformHost` bridge (`HeadlessPlatformHost`, `WebPlatformHost` `postMessage`, `SdlPlatformHost` via SDL3), `InputActionMap` (runtime rebinding, analog deadzones, gamepad unification), `AssetManager` (VFS + `TaskGraph` async decode, ref-counting, LRU eviction, hot-reload invalidation), `SceneManager`/`Prefab` (binary `.scene` serialization, additive/switch loading), and `MoonLiteEngine` runtime facade with fixed phase sync points (`PreUpdate`, `PostUpdate`, `PostPhysics`, `PreRender`).
- `tools/forge` — CLI tool (`dluau`, `compile`, `pack`, `publish` with FastCDC + SRI manifest, `import-gltf` via `cgltf` + `meshoptimizer` + `stb_image`, `forge daemon` JSON-RPC for shader/script/asset/watch/publish, plus `SceneDocument`, `PlayModeSession` rollback, `UndoHistory`, and `.meta` AssetDatabase with BLAKE3/GUID/thumbnails). Legacy `forge watch` / `forge editor` CLI commands are removed in favor of `forge daemon` and MoonLite Studio.
- `samples/vertical_slice` — E1 3D vertical slice demo supporting `--sdl`, `--frames N`, and `--hot-reload <port>`.
- `samples/core_breach` — **《核心过载 / Core Breach》** 4-zone Top-Down Twin-Stick WebGPU Showcase (GPU Compute Particles up to 65k, GPU Boids/Flow-Field Swarm up to 2,048, GPU Bullet-Hell + coarse collision, Clustered Dynamic Point Lights, SSR wet-floor reflections, Chromatic Aberration & Shockwave distortion, 6-mode Render Pass Visualizer `1`-`6`, Berserk stress toggle `B`, collapsible Engine Inspector HUD `Tab`/`F1`, plus HTML5 WebGPU `index.html`).
- `samples/windborne_isle` — **《逐风之屿 / Windborne Isle》** 4-zone 3D Open-World Gliding & Exploration WebGPU Showcase (CDLOD continuous terrain, 65k GPU-culled grass tufts with player/wake bending, Gerstner/caustics/foam/wake lagoon water, Rayleigh/Mie sky + 3D volumetric clouds raymarching + God Rays, GPU Verlet cape cloth simulation, interactive World Environment Inspector with Time-of-Day `T`, Wind Strength `G`, and Freeze Culling Camera `F`, plus HTML5 WebGPU `index.html`).
- `samples/lunar_loom` — **《月织：镜渊回响 / LUNAR LOOM: Echoes of the Mirror Abyss》** browser WebGPU action-puzzle portfolio game: weave light loops on a 185-tile mirror lattice, close loops to purify the field, chain combos, dodge/sunder shadow stalkers with Dash & Pulse, and face the Eclipse Sovereign across 3 chapters (Crescent / Gibbous / Eclipse). Pure instanced-cube art direction, custom fullscreen WGSL eclipse sky pass as HDR background, PBR + CSM + IBL + SSR + Bloom + GTAO + FXAA, GPU compute particles, embedded CJK/ASCII font subset, and fully procedural Web Audio adaptive soundtrack + 18 SFX (zero external assets, ~1 MB Release WASM, 60 FPS). Ready-to-run bundle in `dist/lunar_loom/`; see `samples/lunar_loom/README.md`.

## Building & Testing

### Native Release Build (SDL3 + wgpu-native + JoltPhysics + Slang)
```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/samples/moonlite_vertical_slice --frames 5
./build/samples/moonlite_core_breach --autoplay --frames 360
./build/samples/moonlite_windborne_isle --autoplay --frames 360
xvfb-run -a ./build/samples/moonlite_windborne_isle --sdl --autoplay --frames 10
# Or open the prebuilt browser bundle:
(cd dist/lunar_loom && python3 -m http.server 8787)   # http://127.0.0.1:8787/ (WebGPU browser)
```

### SDK / toolchain paths

No SDK path is hardcoded in the build files. Every path can be overridden with a
CMake `-D` flag or the matching environment variable; the default is derived from
`$HOME/.local` (or from `PATH` for `slangc`):

| CMake variable | Environment variable | Default |
| --- | --- | --- |
| `MOONLITE_SDK_ROOT` | `MOONLITE_SDK_ROOT` | `$HOME/.local` |
| `MOONLITE_WGPU_SDK_DIR` | `MOONLITE_WGPU_SDK_DIR` | `$MOONLITE_SDK_ROOT/wgpu` |
| `MOONLITE_EMDAWNWEBGPU_PORT` | `MOONLITE_EMDAWNWEBGPU_PORT` | `$MOONLITE_SDK_ROOT/emdawnwebgpu/emdawnwebgpu_pkg/emdawnwebgpu.port.py` |
| `MOONLITE_SLANGC` | `MOONLITE_SLANGC` | found on `PATH` / `$MOONLITE_SDK_ROOT/slang/bin/slangc` |
| `MOONLITE_WASM_OPT` | — | found via `$EMSDK/upstream/bin` / `$MOONLITE_SDK_ROOT/emsdk/upstream/bin` |

For example: `cmake -S . -B build -DMOONLITE_WGPU_SDK_DIR=/path/to/wgpu-native`.

### WASM Production Builds (`emsdk` + `emdawnwebgpu` + `Jolt` SIMD + LTO + `wasm-opt`)
```bash
# Activate your emsdk checkout: point EMSDK at it, or adjust the path below.
source "${EMSDK:-$HOME/.local/emsdk}/emsdk_env.sh"
# Single-threaded LTO + wasm-opt + Core Breach + Windborne Isle + Lunar Loom + Luau standalone size probe
emcmake cmake -S . -B build-wasm -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DMOONLITE_ENABLE_LUAU_COMPILER=OFF \
  -DMOONLITE_SINGLE_THREADED=ON \
  -DMOONLITE_ENABLE_LTO=ON \
  -DMOONLITE_BUILD_TOOLS=OFF
cmake --build build-wasm --target moonlite_vertical_slice moonlite_core_breach moonlite_windborne_isle moonlite_lunar_loom moonlite_luau_size_probe -j
node build-wasm/samples/moonlite_vertical_slice.js
node build-wasm/samples/moonlite_core_breach.js
node build-wasm/samples/moonlite_windborne_isle.js
node build-wasm/samples/moonlite_lunar_loom.js
node build-wasm/tests/moonlite_luau_size_probe.js

# Multi-threaded WASM (-pthread -sPTHREAD_POOL_SIZE=4)
emcmake cmake -S . -B build-wasm-mt -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DMOONLITE_ENABLE_LUAU_COMPILER=OFF \
  -DMOONLITE_SINGLE_THREADED=OFF \
  -DMOONLITE_ENABLE_LTO=ON \
  -DMOONLITE_BUILD_TOOLS=OFF
cmake --build build-wasm-mt --target moonlite_vertical_slice -j
node build-wasm-mt/samples/moonlite_vertical_slice.js
```

### MoonLite Studio WASM (`studio-wasm` preset)

```bash
source "${EMSDK:-$HOME/.local/emsdk}/emsdk_env.sh"
emcmake cmake --preset studio-wasm
cmake --build --preset studio-wasm -j
# Outputs build-studio-wasm/tools/editor_core/moonlite_studio.js + moonlite_studio.wasm
```

The generated module is loaded by `moonlite-studio/src/vs/workbench/contrib/moonlite/worker/moonliteViewport.worker.ts`.
Its exported C API (`ml_studio_wasm_init`, `ml_studio_wasm_tick`, `ml_studio_wasm_resize`,
`ml_studio_wasm_shutdown`, command/schema/snapshot/asset/debug/RPC bridges) keeps rendering and
the portable editor core off the VS Code renderer thread.

### Forge Daemon + Studio Tooling (Phase 3/4)

`forge daemon [--workspace dir]` speaks JSON-RPC 2.0 over Content-Length framed stdio for
`shader.compile`, `script.compile`, `types.generate`, `asset.importGltf`, `asset.importTexture`,
`asset.scan`, `watch.start/stop/changed`, and `publish.bundle` (FastCDC + BLAKE3 SRI manifest).
The Studio Worker exposes JSON-RPC command transactions (`command.transaction` etc.) so AI/MCP
tools can batch scene edits into a single Undo unit, plus `vfs.read.request`/`vfs.write.request`
async file bridging for Web OPFS/Desktop providers. Legacy `forge watch` / `forge editor` CLI
commands have been removed; use `forge daemon --transport ws` and MoonLite Studio instead. CI
builds `moonlite_studio_wasm` separately with an independent Brotli size budget.

### ASan + UBSan + LSan Verification
```bash
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DMOONLITE_ENABLE_ASAN=ON -DMOONLITE_ENABLE_UBSAN=ON
cmake --build build-asan -j
LSAN_OPTIONS=suppressions=lsan_suppressions.txt ctest --test-dir build-asan --output-on-failure
```
