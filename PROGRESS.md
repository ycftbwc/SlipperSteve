# SlipperSteve — Progress & Architecture Log

Last updated: 2026-12-17  
Repository: https://github.com/ycftbwc/SlipperSteve  
Current Milestone: **Milestone 1 Complete** (Window, Renderer, CI Pipeline, Benchmark)

---

## 1. Locked Technical Decisions

| Area | Choice | Rationale |
|---|---|---|
| Language & Std | **C++20** (`-fno-exceptions -fno-rtti`) | Zero GC pauses, fast startup, exact bit-level control over packets/physics/GPU buffers. |
| Build Policy | **GitHub Actions only** (`ubuntu-24.04`, Clang + lld + Ninja) | Zero local compilation or package installs (`TASK.md`). Target `-O3 -march=goldmont-plus -mtune=goldmont-plus -flto=thin -fno-plt` (SSE4.2, zero AVX verified by `objdump` in CI). |
| Windowing & Input | **Direct Wayland** (`wl_compositor`, `xdg-shell`, `zwp_relative_pointer_v1`, `zwp_pointer_constraints_v1`, `wp_tearing_control_v1`) + `libxkbcommon` | Zero SDL/GLFW runtime bloat; direct `wp_tearing_control_v1` `ASYNC` hint for `dwlnext` tearing page flips; raw unaccelerated mouse deltas. |
| Graphics API | **EGL 1.5 + OpenGL 4.6 Core (`iris`)** via `eglGetProcAddress` | Mature Mesa `iris` driver on Gemini Lake UHD 605 (`hasvk` Vulkan suffers WSI bugs & severe Gen9.5 stalls on Mesa 26.2.x). No `libX11`, `libGLX`, or `libGL.so` linked. |
| World Renderer | **AZDO Single-Call MDI** (`glMultiDrawElementsIndirect`) + **8-byte `PackedQuad`** + **Reversed-Z `[0, 1]`** | 1 draw call for entire visible world; persistent-coherent ring buffers (`kInFlight=2`); CPU frustum culling + front-to-back `uint64_t` sort for Gen9.5 Hi-Z early-Z. |
| Mesher | **Greedy Meshing** on `18×18×18` L1d-sized `PaddedSection` (`11,664 B`) | Fits completely inside N5000's 24 KiB L1d cache; 4-thread generation & meshing. |
| User Choices (Q1–Q4) | Public repo `ycftbwc/SlipperSteve`; `hit_delay_fix` (default `false`) & `item_scroller_ticks_per_click` (default `1`) configurable; audio deferred to M7 (hit/block cues only); default username randomized (`Slipper_<6 hex>`), overridable via `--user`. | Matches user's `yenimc/instances/pvp` profile (`89°` static FOV, vanilla `1.0` sensitivity GCD, fullscreen, VSync off). |

---

## 2. Target Hardware & Runtime Profile

- **CPU**: Intel Pentium Silver N5000 (Goldmont Plus, 4c/4t @ 1.1–2.7 GHz, 24 KiB L1d/core, 4 MiB L2, SSE4.2, no AVX)
- **GPU**: Mesa Intel UHD Graphics 605 (GLK 3), OpenGL `4.6 (Core Profile) Mesa 26.2.6-arch1.1.1` (`iris`)
- **Display**: Native Wayland (`dwlnext`, no XWayland), `HDMI-A-1` `1024×768 @ 76.94 Hz`
- **Binary**: `./bin/slippersteve` — **84,944 bytes (~83 KiB)** stripped

---

## 3. Milestone 1 Benchmark Results (Measured on Target PC)

### Optimization Pass History (8-Chunk PvP Arena, `1024×768`, Fullscreen, Tearing ON)

| Build | Avg FPS | 1% Low FPS | p50 ms | p99 ms | CPU ms | GPU ms | Mesh ms | Launch ms | RSS MiB |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Baseline (`657261e`) | 875.7 | 330.0 | 1.173 | 2.131 | 0.148 | 1.112 | 20.83 | 125.27 | 52.09 |
| **Opt Pass 1 (`40b47d2`)** | **963.8** | **313.7** | **1.111** | **2.400** | **0.152** | **1.007** | **13.35** | **117.82** | **52.18** |

Changes in Opt Pass 1: branchless GLSL vertex shader LUTs (eliminating 6-way SIMD8 divergence), `uint64_t` bit-packed frustum sort keys, 4-thread + chunk-AABB-culled arena generation.

### Full Repeatable Matrix (`Opt Pass 1`, `40b47d2`)

| Scenario | Avg FPS | 1% Low | 0.1% Low | p50 ms | p99 ms | CPU ms | Swap ms | GPU ms | Launch ms | RSS MiB |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Bare ceiling (`--chunks 0`, 4s) | 3912.3 | 671.5 | 281.0 | 0.234 | 0.481 | 0.095 | 0.158 | 0.232 | 68.96 | 48.81 |
| **8-chunk default (`--chunks 8`, 5s)** | **963.8** | **313.7** | **204.3** | **1.111** | **2.400** | **0.152** | **0.880** | **1.007** | **117.82** | **52.18** |
| 8-chunk `--no-tearing` (5s) | 978.3 | 330.7 | 229.2 | 1.105 | 1.737 | 0.149 | 0.869 | 0.992 | 130.26 | 52.27 |
| 8-chunk `--no-glthread` (5s) | 801.8 | 311.3 | 242.8 | 1.188 | 2.608 | 0.163 | 1.079 | 1.212 | 155.77 | 52.16 |
| 8-chunk `--render-scale 0.75` (5s) | 670.4 | 213.5 | 202.7 | 1.257 | 4.560 | 0.099 | 1.388 | 1.370 | 281.13 | 52.24 |
| 8-chunk `--vsync` (2s) | 76.6 | 74.7 | 74.7 | 13.045 | 13.316 | 0.098 | 12.945 | 0.707 | 160.04 | 52.16 |
| 12-chunk stress (`--chunks 12`, 5s) | 775.5 | 431.6 | 239.8 | 1.249 | 1.565 | 0.148 | 1.137 | 1.259 | 218.86 | 52.47 |

*(First-ever launch after clean Mesa shader cache took 1,335.65 ms for GLSL compilation; warm launches run in ~69–130 ms for 0–8 chunks.)*

### Key Profile Findings
- **`mesa_glthread=true` wins (+20.2% FPS)** over `--no-glthread` (`963.8` vs `801.8 FPS`); keep `mesa_glthread` enabled.
- **`render_scale = 1.0` wins (+43.8% FPS)** over `0.75` (`963.8` vs `670.4 FPS`) because `glBlitNamedFramebuffer` costs more memory bandwidth on UHD 605 than flat-shaded fragment shading at `1024×768`.
- **Single biggest cost**: `gpu_ms` (~1.01 ms on 8-chunk), matched 1:1 by `swap_ms` (~0.88 ms). CPU submit takes only `0.152 ms`.

---

## 4. Verification Status

### Tested
- CI `test-asan` (`clang++ -fsanitize=address,undefined`): `test_packed_quad`, `test_greedy_mesher`, `test_frustum`, `test_config_and_bench` — all passing.
- CI `build-release`: release unit tests, `ldd` runtime dependency audit (zero X11/GLX/libGL), `objdump -d` zero-AVX check for Goldmont Plus.
- Live hardware benchmarks on `dwlnext` (`chunks=0/8/12`, tearing/no-tearing, glthread A/B, render-scale A/B, vsync lock).

### Untested
- Interactive mouse look & WASD fly feel on physical mouse/keyboard (automated headless runs used `--benchmark` mode).
- Multi-minute thermal soak stability under sustained uncapped load.
- Networking, protocol 47 packets, world chunk loading, player physics, combat, inventory, HUD (Milestones 2–7).

---

## 5. Next Steps: Milestone 2
- Protocol 47 TCP + `epoll` + `zlib` compression/decompression network thread + SPSC lock-free queues.
- Offline login handshake (`C00 Handshake` -> `C00 LoginStart` -> `S03 SetCompression` -> `S02 LoginSuccess`) with randomized `Slipper_xxxxxx` or `--user`.
- KeepAlive (`S00` -> `C00`), Transaction echo (`S32` -> `C0F`), `C15 ClientSettings`, `C17 MC|Brand("vanilla")`, BungeeCord/Velocity server switching (`S01` / `S07`), and interactive chat/commands (`/login`, `/register`, `/server`).
