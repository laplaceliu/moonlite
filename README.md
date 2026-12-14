# MoonLite Game Engine

**MoonLite** is a C++23 + Luau + WebGPU 3D-first game engine designed for single-core dual-target execution (Native Desktop & WebAssembly/WebGPU).

## Architecture

- `engine/core` — 4-tier memory subsystem (Persistent, Level Arena, Frame Linear, 16KB/64B SlabPool), `std::expected` error handling, 3D math, BLAKE3-256 hashing, `JobSystem`, `TaskGraph` (non-Asyncify state machine), and `FixedStepLoop`.
- `engine/ecs` — Archetype SoA ECS with 16KB/64B chunks, 32-bit algebraic `EntityId` (20-bit index + 12-bit generation with permanent slot quarantine after 4095 reuses), segmented deferred `CommandQueue`, and hierarchical `TransformSystem`.
- `engine/vfs` — Virtual File System and `.gpak` streaming package format with `BootManifest`, BLAKE3-256 chunk verification, hot-reload overlay, and content-hash caching.
- `engine/script_luau` — Sandboxed Luau VM (`-fno-exceptions -fno-rtti`, `LUA_USE_LONGJMP=1`), two-phase `luau_trampoline`, tagged lightuserdata Entity handles, weak-ref resource handles with `:destroy()`, 48-byte zero-copy `TransformPacket` buffer protocol, sticky CPU interrupt watchdog, per-`memcat` quota enforcement, and `.d.luau` declaration generation.
- `engine/rhi_webgpu` — WebGPU-aligned RHI (`maxBindGroups = 4`, quality tiers, `device.lost` CPU descriptor retention & recovery) and declarative `RenderGraph` with dead-pass culling & transient texture aliasing.
- `engine/render` — Clustered Forward+ GPU-Driven renderer and `.mesh` quantized binary asset format.
- `engine/physics` — 3D `PhysicsWorld`, `CharacterVirtual`, and batch raycast/overlap/sweep APIs.
- `engine/anim` — `.anim` compressed quaternion curves and skeletal pose evaluator.
- `engine/audio` — Lock-free SPSC ring buffer mixer (`AudioWorklet`/`SharedArrayBuffer` model), 3D cone attenuation, and reverb bus.
- `engine/platform` & `engine/runtime` — `PlatformHost` bridge and `MoonLiteEngine` runtime facade.
- `tools/forge` — CLI tool for `.d.luau` generation, Luau bytecode compilation, `.gpak` packing, and inspection.
- `samples/vertical_slice` — E1 3D vertical slice demo.

## Building & Testing

### Release Build & Benchmarks
```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/samples/moonlite_vertical_slice
```

### ASan + UBSan Verification
```bash
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DMOONLITE_ENABLE_ASAN=ON -DMOONLITE_ENABLE_UBSAN=ON
cmake --build build-asan -j
ctest --test-dir build-asan --output-on-failure
```
