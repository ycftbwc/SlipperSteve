# SlipperSteve — Progress & Architecture Log

Last updated: 2026-12-17  
Repository: https://github.com/ycftbwc/SlipperSteve  
Current Milestone: **Milestone 5 Complete** -> Starting **Milestone 6** (Wave 3)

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
| Networking | **Non-blocking `epoll` TCP (`TCP_NODELAY`) + `zlib`** + `PacketFramer` | Inline `S00 KeepAlive` echo and `S03`/`S46 SetCompression` on net thread; `C17 MC|Brand("vanilla")`, `C15 ClientSettings`, `S01`/`S07` Bungee/Velocity switch reset, `S32->C0F` echo, 20 TPS `C03..C06`/`C0B` movement & `C07/C08/C09/C0D/C0E/C16` inventory/menu packets. |
| Movement Physics | **Exact 1.8.9 20 TPS simulation** (`MathHelper` LUT + 1.8.9 `AxisAlignedBB` collisions) | All 1.8.9 slab/stair/fence/ladder/web/water/ice bounds, 2-D sprint/sneak/jump mechanics, `S12` velocity, `S27` explosion, `S20` attributes, `S39` abilities, `S1D`/`S1E` Speed/Slowness/JumpBoost, edge-clamp sneaking. |
| Inventory & Menus | **Byte-exact `ItemStack` NBT + `InventoryState` + `servers.dat`** | Full `S09`/`S2D`–`S30` container/player slot mapping, mode 0/1/2/4 `C0E` pre-click wire preservation, tick-rate-limited `ItemScroller` (`--item-scroller-ticks N`), HUD hotbar/container grid/tooltip, `F6` Server Switcher. |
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

### Milestone 4 (`d157861`, CI `50097933301`, 298,496 B)
- **M1 8-chunk regression check (`--chunks 8`, 5s)**: **1299.9 FPS avg**, 512.1 1% low, p50 `0.743 ms`, p99 `0.971 ms`, CPU `0.140 ms`, GPU `0.746 ms`, launch `154.43 ms`, RSS `53.11 MiB`.
- **Mock server `--auto-walk 5 --auto-quit 6`**: `rx=12 tx=127`, `keepalives=5`, `tx_confirms=1`, `poslooks=1`, **setbacks=0**, `ticks=112`, moved from `(0.50, 66.00, -24.50)` to mid `(5.98, 64.00, -5.92)` with exact `C0B` transitions (`[3, 4, 0, 1]`), **1148.9 FPS avg** (320.0 1% low, RSS `65.00 MiB`).
- **Live servers (`--auto-walk`)**:
  - `mc.universocraft.com:25565` (8s): passed client verification, joined lobby (`chunks=49 quads=1451`), walked to `(3.30, 38.00, 3.70)` with **0 setbacks after spawn**, `rx=126 tx=169`, `ticks=146`, **1194.5 FPS avg**, RSS `51.96 MiB`.
  - `play.jartexnetwork.com:25565` (11s): `rx=172 tx=225`, `keepalives=8`, `ticks=192`, **1601.1 FPS avg**, RSS `51.95 MiB`.
  - `play.pika-network.net:25565` (5s idle): `rx=150 tx=78`, `keepalives=2`, `setbacks=0`, `ticks=70`, **1826.8 FPS avg**, RSS `51.56 MiB`.

### Milestone 5 (`abe5de6`, CI `50099886828`, 366,008 B)
| Scenario | Avg FPS | 1% Low | p50 ms | p99 ms | CPU ms | GPU ms | Launch ms | RSS MiB |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Mock E2E `--auto-menu-test` (`25575`, 5s) | **1425.9** | 437.4 | 0.757 | 1.038 | 0.232 | 0.608 | 287.32 | 69.72 |
| Live `play.pika-network.net:25565` (5s) | **2449.8** | 516.5 | 0.323 | 0.759 | 0.124 | 0.328 | 106.62 | 51.59 |
| Live `mc.universocraft.com:25565` (7s) | **1317.4** | 384.2 | 0.860 | 1.114 | 0.148 | 0.634 | 106.50 | 51.80 |
| Switcher startup `--menu` (1.5s) | **1365.4** | 612.3 | 0.574 | 1.040 | 0.096 | 0.339 | 103.64 | 50.28 |
| M1 8-chunk regression check (`--chunks 8`, 3s) | **1203.3** | 476.7 | 0.726 | 1.373 | 0.141 | 0.806 | 122.26 | 53.24 |

- **Mock E2E menu verification (`--auto-menu-test`)**: `[auto-menu] PASS (held=0->1->0, C08 compass, S2D menu, C0E slot=11, S07 switched)` — server received `held_changes=[1, 0]`, `uses=1`, exact `menu_clicks=[(1, 11, 0, 1, 0, 355)]`, `open_win=1`, `set_slot=4`, `win_items=1`, `respawns=2`, `setbacks=0`.
- **Real `servers.dat` + live servers**: Parsed all **6 servers** cleanly (`servers_dat=6(1)`); decoded `set_slot=6, win_items=2` on PikaNetwork and `set_slot=42, win_items=2` on UniversoCraft with zero errors.

---

## 4. Verification Status

### Tested (M1–M5)
- CI `test-asan` (`clang++ -fsanitize=address,undefined`): `test_packed_quad`, `test_greedy_mesher`, `test_frustum`, `test_config_and_bench`, `test_protocol47_codec_and_framer`, `test_png_and_palette`, `test_chunk_world_mesher_and_pool`, `test_physics_and_collisions`, `test_inventory_and_servers_dat` — all passing.
- CI `build-release`: release tests, `ldd` audit, `objdump -d` zero-AVX verification.
- Live hardware benchmarks on `dwlnext` + mock 1.8.9 server E2E (`/register`, `/login`, `/switch`, `--auto-walk`, `--auto-menu-test`) + live PikaNetwork, JartexNetwork, and UniversoCraft connects.

### Untested so far
- Interactive physical mouse/keyboard gameplay loop & UI drag (`ItemScroller` tested via deterministic unit test; interactive mouse/chat UI not manually driven).
- Milestones 6–7 (entities/blobbies/combat & final PvP HUD/audio cues/PGO).

---

## 5. Active Next Steps: Milestone 6 & Milestone 7
1. **M6**: Entity tracking (`S0C`/`S0F`/`S12`–`S14`/`S16`–`S19`/`S04`), dynamic `Blobbies` player/entity mesh renderer, 1.8.9 combat raycast & `3.0`-block AABB reach, configurable `hit_delay_fix`, `C0A` swing + `C02` UseEntity packet ordering, sprint reset/knockback.
2. **M7**: Full PvP HUD (Health/Armor/CPS/Keystrokes/ToggleSprint/Ping/Coords + Inventory Armor Display + Scoreboard + Tab List `S38` + Bossbar + ActionBar), Miniaudio hit & block sound cues (Q3), final `--pgo` / perf optimization pass.
