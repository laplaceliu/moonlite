# MoonLite Game Engine

**MoonLite** is a C++23 + Luau + WebGPU 3D-first game engine designed for single-core dual-target execution (Native Desktop & WebAssembly/WebGPU).

## Architecture

- `engine/core` — 4-tier memory subsystem (Persistent, Level Arena, Frame Linear, 16KB/64B SlabPool), `std::expected` error handling, 3D math, BLAKE3-256 hashing, `JobSystem`, `TaskGraph` (non-Asyncify state machine), and `FixedStepLoop`.
- `engine/ecs` — Archetype SoA ECS with 16KB/64B chunks, 32-bit algebraic `EntityId` (20-bit index + 12-bit generation with permanent slot quarantine after 4095 reuses), segmented deferred `CommandQueue`, and hierarchical `TransformSystem`.
- `engine/vfs` — Virtual File System and `.gpak` streaming package format with `BootManifest`, BLAKE3-256 chunk verification, hot-reload overlay, and content-hash caching.
- `engine/script_luau` — Sandboxed Luau VM (`-fno-exceptions -fno-rtti`, `LUA_USE_LONGJMP=1`), two-phase `luau_trampoline`, tagged lightuserdata Entity handles, weak-ref resource handles with `:destroy()`, 48-byte zero-copy `TransformPacket` buffer protocol, sticky CPU interrupt watchdog, per-`memcat` quota enforcement, and `.d.luau` declaration generation.
- `engine/rhi_webgpu` — Standardized `webgpu.h` RHI (`wgpu-native` on Desktop, `emdawnwebgpu` on WebAssembly, `maxBindGroups = 4`, quality tiers, `device.lost` CPU descriptor retention & recovery) and declarative `RenderGraph` with dead-pass culling & transient texture aliasing.
- `engine/render` — Slang-to-WGSL compiled Clustered Forward+ GPU-Driven PBR/IBL renderer (`gpu_cull.slang`, `cluster_light.slang`, `pbr_forward.slang`), `.mesh` quantized binary asset format, and KTX2 v2.0 mipmapped Zstd texture loader.
- `engine/physics` — 3D `PhysicsWorld`, `CharacterVirtual`, and batch raycast/overlap/sweep APIs backed by real `JoltPhysics v5.3.0`.
- `engine/anim` — `.anim` compressed quaternion curves and skeletal pose evaluator.
- `engine/audio` — Lock-free SPSC ring buffer mixer (`AudioWorklet`/`SharedArrayBuffer` model), 3D cone attenuation, and reverb bus.
- `engine/platform` & `engine/runtime` — `PlatformHost` bridge (`HeadlessPlatformHost` & `SdlPlatformHost` via SDL3) and `MoonLiteEngine` runtime facade.
- `tools/forge` — CLI tool for `.d.luau` generation, Luau bytecode compilation, `glTF` → `.mesh`/`.anim`/`.ktx2` asset importing (`cgltf` + `meshoptimizer`), `.gpak` packing/inspection, and RFC 6455 WebSocket incremental hot-reload (`watch`).
- `samples/vertical_slice` — E1 3D vertical slice demo (headless & `--sdl --frames N`).

## Building & Testing

### Native Release Build (SDL3 + wgpu-native + JoltPhysics + Slang)
```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/samples/moonlite_vertical_slice
xvfb-run -a ./build/samples/moonlite_vertical_slice --sdl --frames 5
```

### WASM Production Build (`emsdk` + `emdawnwebgpu` + `Jolt` SIMD)
```bash
source /home/antigravity/sdk/emsdk/emsdk_env.sh
emcmake cmake -S . -B build-wasm -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DMOONLITE_ENABLE_LUAU_COMPILER=OFF \
  -DMOONLITE_ENABLE_LTO=OFF
cmake --build build-wasm --target moonlite_vertical_slice -j
node build-wasm/samples/moonlite_vertical_slice.js
```

### ASan + UBSan Verification
```bash
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DMOONLITE_ENABLE_ASAN=ON -DMOONLITE_ENABLE_UBSAN=ON
cmake --build build-asan -j
ASAN_OPTIONS=detect_leaks=0 ctest --test-dir build-asan --output-on-failure
```
