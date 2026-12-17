# SlipperSteve — Progress & Architecture Log

Last updated: 2026-12-17  
Repository: https://github.com/ycftbwc/SlipperSteve  
Current Milestone: **Milestone 3 Complete** -> Starting **Milestone 4**

---

## 1. Locked Technical Decisions

| Area | Choice | Rationale |
|---|---|---|
| Language & Std | **C++20** (`-fno-exceptions -fno-rtti`) | Zero GC pauses, fast startup, exact bit-level control over packets/physics/GPU buffers. |
| Build Policy | **GitHub Actions only** (`ubuntu-24.04`, Clang + lld + Ninja) | Zero local compilation or package installs (`TASK.md`). Target `-O3 -march=goldmont-plus -mtune=goldmont-plus -flto=thin -fno-plt` (SSE4.2, zero AVX verified by `objdump` in CI). |
| Windowing & Input | **Direct Wayland** (`wl_compositor`, `xdg-shell`, `zwp_relative_pointer_v1`, `zwp_pointer_constraints_v1`, `wp_tearing_control_v1`) + `libxkbcommon` | Zero SDL/GLFW runtime bloat; direct `wp_tearing_control_v1` `ASYNC` hint for `dwlnext` tearing page flips; raw unaccelerated mouse deltas + UTF-8 text input. |
| Graphics API | **EGL 1.5 + OpenGL 4.6 Core (`iris`)** via `eglGetProcAddress` | Mature Mesa `iris` driver on Gemini Lake UHD 605 (`hasvk` Vulkan suffers WSI bugs & severe Gen9.5 stalls on Mesa 26.2.x). No `libX11`, `libGLX`, or `libGL.so` linked. |
| World Renderer | **AZDO MDI** (`glMultiDrawElementsIndirect`) + **8-byte `PackedQuad`** + **Reversed-Z `[0, 1]`** + **24 MiB `QuadPool`** | 1 opaque MDI draw (+1 translucent MDI pass when glass/water present); segregated size-class O(1) GPU quad pool with 2-frame deferred frees; CPU frustum + BFS CaveCulling (`vis_mask`). |
| Mesher & Assets | **2-thread Greedy Mesher** on `18×18×18` L1d-sized `PaddedSection` (`11,664 B`) + runtime ZIP/PNG pack loader | Loads `OneCraft-1.8.zip`, `F8thful - 1.8.9 - v1.2.zip`, and `minecraft-1.8.9-client.jar` at runtime (`113` textures loaded, `removeGroundFoliage` matching `patcher.json`). |
| Networking | **Non-blocking `epoll` TCP (`TCP_NODELAY`) + `zlib`** + `PacketFramer` | Inline `S00 KeepAlive` echo and `S03`/`S46 SetCompression` on net thread; `C17 MC|Brand("vanilla")`, `C15 ClientSettings`, `S01`/`S07` Bungee/Velocity switch reset, `S32->C0F` echo, 20 TPS `C03`/`C05`. |
| User Choices (Q1–Q4) | Public repo `ycftbwc/SlipperSteve`; `hit_delay_fix` (default `false`) & `item_scroller_ticks_per_click` (default `1`) configurable; audio deferred to M7 (hit/block cues only); random username (`Slipper_<6 hex>`), overridable via `--user`. | Matches user's `yenimc/instances/pvp` profile (`89°` static FOV, vanilla `1.0` sensitivity GCD, fullscreen, VSync off). |

---

## 2. Target Hardware & Runtime Profile

- **CPU**: Intel Pentium Silver N5000 (Goldmont Plus, 4c/4t @ 1.1–2.7 GHz, 24 KiB L1d/core, 4 MiB L2, SSE4.2, no AVX)
- **GPU**: Mesa Intel UHD Graphics 605 (GLK 3), OpenGL `4.6 (Core Profile) Mesa 26.2.6-arch1.1.1` (`iris`)
- **Display**: Native Wayland (`dwlnext`, no XWayland), `HDMI-A-1` `1024×768 @ 76.94 Hz`

---

## 3. Benchmark & Verification History (Measured on Target PC)

### Milestone 1 (`40b47d2`, CI `50092548890`, 84,944 B)
- **Bare ceiling (`--chunks 0`, 4s)**: **3912.3 FPS avg**, 671.5 1% low, p50 `0.234 ms`, launch `68.96 ms`, RSS `48.81 MiB`.
- **8-chunk PvP arena (default, tearing on)**: **963.8 FPS avg**, 313.7 1% low, p50 `1.111 ms`, p99 `2.400 ms`, CPU `0.152 ms`, GPU `1.007 ms`, mesh `13.35 ms`, launch `117.82 ms`, RSS `52.18 MiB`.
- **8-chunk A/B findings**: `mesa_glthread=true` beats `--no-glthread` (`963.8` vs `801.8 FPS`); `render_scale=1.0` beats `0.75` (`963.8` vs `670.4 FPS`); `--vsync` locks cleanly at `76.6 FPS`.
- **12-chunk stress**: **775.5 FPS avg**, 431.6 1% low, p50 `1.249 ms`, p99 `1.565 ms`, RSS `52.47 MiB`.

### Milestone 2 (`d8f1f30`, CI `50095240527`, 154,240 B)
- **Mock Protocol 47 server (`mock_server_189.py`, `/register`, `/login`, `/switch`)**: Connected, zlib compression enabled, echoed 4 KeepAlives & 1 ConfirmTransaction, handled double `Respawn` (`dim 1 -> 0`), sent `MC|Brand("vanilla")` & 84 ticks at 20 TPS; **3360.2 FPS avg**, 595.4 1% low, p99 `0.468 ms`, RSS `55.75 MiB`.
- **Live `play.pika-network.net:25565` (8s smoke)**: Offline login succeeded (`LoginSuccess`, `JoinGame`, `PosLook #1/#2`), echoed 6 KeepAlives, 132 ticks, parsed UTF-8 Turkish chat, 0 kicks; **1781.5 FPS avg**, 385.1 1% low, p99 `1.189 ms`, launch `99.16 ms`, RSS `50.91 MiB`.

### Milestone 3 (`6b6bae8`, CI `50096396979`, 260,096 B)
| Scenario | Avg FPS | 1% Low | p50 ms | p99 ms | CPU ms | GPU ms | Launch ms | RSS MiB |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| M1 8-chunk regression check (`--chunks 8`, 3s) | **1350.2** | 541.9 | 0.723 | 0.938 | 0.139 | 0.718 | 279.75 | 54.72 |
| Mock server `S26` 8-chunk + `/switch` (BFS occlusion ON, 4.5s) | **1425.7** | 476.6 | 0.733 | 1.205 | 0.229 | 0.630 | 287.21 | 65.57 |
| Mock server `S26` 8-chunk + `/switch` (`--no-occlusion`, 4.5s) | 921.4 | 313.7 | 1.125 | 1.713 | 0.190 | 0.976 | 98.72 | 65.48 |
| Live `play.pika-network.net:25565` lobby (9.5s, 25 chunks) | **1422.0** | 308.1 | 0.692 | 2.047 | 0.158 | 0.601 | 138.77 | 51.44 |

- **Resource pack loader**: Loaded **113 textures** from `OneCraft-1.8.zip` -> `F8thful - 1.8.9 - v1.2.zip` -> `minecraft-1.8.9-client.jar`.
- **BFS CaveCulling A/B**: Enabling BFS `vis_mask` occlusion raised mock 8-chunk streaming FPS from **921.4 → 1425.7 FPS (+54.7%)** and cut GPU time from **0.976 → 0.630 ms**.
- **Live PikaNetwork check**: Received 3 `S26 MapChunkBulk` packets (`10 + 10 + 5 = 25` chunks; auth limbo box has 1 non-empty section = 6 quads; verified via raw packet probe).

---

## 4. Verification Status

### Tested (M1–M3)
- CI `test-asan` (`clang++ -fsanitize=address,undefined`): `test_packed_quad`, `test_greedy_mesher`, `test_frustum`, `test_config_and_bench`, `test_protocol47_codec_and_framer`, `test_png_and_palette`, `test_chunk_world_mesher_and_pool` — all passing.
- CI `build-release`: release tests, `ldd` audit, `objdump -d` zero-AVX verification.
- Live hardware benchmarks on `dwlnext` + live `play.pika-network.net:25565` connect & chunk decoding.

### Untested so far
- Interactive physical mouse/keyboard gameplay loop & chat typing UX.
- Milestones 4–7 (movement physics, inventory/menus, entities/combat, full HUD/audio).

---

## 5. Active Next Steps: Milestone 4 & Milestone 5
1. **M4**: Exact 1.8.9 `MathHelper` LUT, all 1.8.9 block collision boxes, `PlayerPhysics` 20 TPS tick loop + `C03..C06`/`C0B` anti-cheat ordering, ToggleSprint, `--auto-walk` live verification with 0 `S08` setbacks.
2. **M5**: Wayland pointer coordinates/wheel, full Slot/NBT parser, `InventoryState` (`S2D`–`S30`, `C0D`/`C0E`/`C09`/`C08`), configurable `ItemScroller`, `servers.dat` NBT loader & live server switcher menu.
