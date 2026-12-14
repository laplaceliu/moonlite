# MoonLite Game Engine

**MoonLite** is a C++23 + Luau + WebGPU 3D-first game engine designed for single-core dual-target execution (Native Desktop & WebAssembly/WebGPU).

## Architecture

- `engine/core` — 4-tier memory subsystem (Persistent, Level Arena, Frame Linear, 16KB/64B SlabPool), `std::expected` error handling, 3D math (`perspective_zo`/`ortho_zo`), full BLAKE3-256 & keyed BLAKE3-256 MAC (`blake3_keyed_256`), `JobSystem`, `TaskGraph` (non-Asyncify state machine), and `FixedStepLoop`.
- `engine/ecs` — Archetype SoA ECS with 16KB/64B chunks, 32-bit algebraic `EntityId` (20-bit index + 12-bit generation with permanent slot quarantine after 4095 reuses), segmented deferred `CommandQueue`, reusable-scratch `TransformSystem`, and bulk C++ `MovementSystem::integrate_velocities`.
- `engine/vfs` — Virtual File System with `.gpak` streaming (`ChunkCompression::Zstd` via Zstd 1.5.7, `GpakStreamSession` Essential-first + byte-range streaming), `BootManifest`, BLAKE3-256 verification, hot-reload overlay, full `Hash256` LRU cache, and `OpfsCacheBridge`.
- `engine/script_luau` — Sandboxed Luau VM (`-fno-exceptions -fno-rtti`, `LUA_USE_LONGJMP=1`), registry-driven C++/`.d.luau` bindings (`IScriptEngineBridge` covering ECS/Transform buffers, `raycast_batch`, `overlap_sphere`, `create_mesh`/`create_audio_emitter` handles, camera/listener, input, UI, animation), `MLSG` keyed BLAKE3 bytecode signatures, manifest-driven Capability Objects (`cloud_save`, `leaderboard`, `iap`, `multiplayer`), `string.rep`/`table.sort` DoS guards, and isolated `ModVmPool` (`118.4 KB` Brotli standalone probe).
- `engine/rhi_webgpu` — Standardized `webgpu.h` RHI (`wgpu-native` on Desktop, `emdawnwebgpu` on WebAssembly, `maxBindGroups = 4`, compressed texture feature detection, adaptive resolution scaling, CPU descriptor retention with opt-out `retain_cpu_copy`, time-sliced `RhiUploadQueue`, `device.lost` recovery) and `RenderGraph` with dead-pass culling & transient resource aliasing.
- `engine/render` — Full 7-pass Slang-to-WGSL pipeline (`depth_prepass.slang`, `hiz_downsample.slang`, race-free multi-workgroup `gpu_cull.slang`, `cluster_light.slang`, 4-cascade CSM shadow atlas, `pbr_forward.slang` with KTX2/IBL/BRDF LUT & skinning bones, `post_fx.slang` GTAO+Bloom+ACES, `ui_overlay.slang` MSDF text, `object_id_pick.slang` GPU picking), `.mesh` quantized asset format, and mipmapped Zstd `.ktx2`.
- `engine/physics` — 3D `PhysicsWorld`, `CharacterVirtual`, and batch raycast/overlap/sweep APIs backed by real `JoltPhysics v5.3.0`.
- `engine/anim` — `.anim` compressed quaternion curves and skeletal pose evaluator.
- `engine/audio` — Lock-free SPSC ring buffer mixer (`AudioWorklet`/`SharedArrayBuffer` JS registration), 4:1 IMA-ADPCM `AudioStreamDecoder`, 3D cone attenuation, and reverb bus.
- `engine/platform` & `engine/runtime` — `PlatformHost` bridge (`HeadlessPlatformHost`, `WebPlatformHost` `postMessage`, `SdlPlatformHost` via SDL3) and `MoonLiteEngine` runtime facade with fixed phase sync points (`PreUpdate`, `PostUpdate`, `PostPhysics`, `PreRender`).
- `tools/forge` — CLI tool (`dluau`, `compile`, `pack`, `publish` with FastCDC + SRI manifest, `import-gltf` via `cgltf` + `meshoptimizer` + `stb_image`, RFC 6455 WebSocket `watch`, plus `SceneDocument`, `PlayModeSession` rollback, and `UndoHistory`).
- `samples/vertical_slice` — E1 3D vertical slice demo supporting `--sdl`, `--frames N`, and `--hot-reload <port>`.
- `samples/core_breach` — **《核心过载 / Core Breach》** 4-zone Top-Down Twin-Stick WebGPU Showcase (GPU Compute Particles up to 65k, GPU Boids/Flow-Field Swarm up to 2,048, GPU Bullet-Hell + coarse collision, Clustered Dynamic Point Lights, SSR wet-floor reflections, Chromatic Aberration & Shockwave distortion, 6-mode Render Pass Visualizer `1`-`6`, Berserk stress toggle `B`, collapsible Engine Inspector HUD `Tab`/`F1`, plus HTML5 WebGPU `index.html`).

## Building & Testing

### Native Release Build (SDL3 + wgpu-native + JoltPhysics + Slang)
```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/samples/moonlite_vertical_slice --frames 5
./build/samples/moonlite_core_breach --autoplay --frames 360
xvfb-run -a ./build/samples/moonlite_core_breach --sdl --autoplay --frames 10
```

### WASM Production Builds (`emsdk` + `emdawnwebgpu` + `Jolt` SIMD + LTO + `wasm-opt`)
```bash
source /home/antigravity/sdk/emsdk/emsdk_env.sh
# Single-threaded LTO + wasm-opt + Core Breach + Luau standalone size probe
emcmake cmake -S . -B build-wasm -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DMOONLITE_ENABLE_LUAU_COMPILER=OFF \
  -DMOONLITE_SINGLE_THREADED=ON \
  -DMOONLITE_ENABLE_LTO=ON \
  -DMOONLITE_BUILD_TOOLS=OFF
cmake --build build-wasm --target moonlite_vertical_slice moonlite_core_breach moonlite_luau_size_probe -j
node build-wasm/samples/moonlite_vertical_slice.js
node build-wasm/samples/moonlite_core_breach.js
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

### ASan + UBSan + LSan Verification
```bash
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DMOONLITE_ENABLE_ASAN=ON -DMOONLITE_ENABLE_UBSAN=ON
cmake --build build-asan -j
LSAN_OPTIONS=suppressions=lsan_suppressions.txt ctest --test-dir build-asan --output-on-failure
```
