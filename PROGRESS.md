# SlipperSteve — Progress & Architecture Log

Last updated: 2026-12-30  
Repository: https://github.com/ycftbwc/SlipperSteve  
Current Milestone: **Game-Only FPS Pass** (`38b5976`)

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
| Entities & Combat | **1/32 Fixed-Point `EntityManager` + Blobbies `EntityRenderer` + 1.8.9 Raycast** | Handles `S0C`/`S0D`/`S0E`/`S0F`/`S13`/`S15`–`S1A`/`S1C`/`S04` with 3-tick lerp; single-draw instanced GL 4.6 Blobbies box renderer (Reversed-Z, team colors, red hurt flash); 3D voxel DDA + `+0.1` AABB `3.0` reach; strict `C0A -> C02` + sprint reset & configurable `hit_delay_fix`. |
| PvP HUD & Audio | **Single-Batch `HudRenderer` (`kMaxQuads=8192`) + `SoundCueEngine`** | `HudState` decodes Tab (`S38`/`S47`), Scoreboard/Teams (`S3B`–`S3E`), Titles (`S45`), ActionBar (`S02 pos=2`), Keystrokes, Armor/Health/Food, CPS, Ping; lock-free synthesized Hit/Crit/Hurt/Block PCM cues via lazy `dlopen("libpulse-simple.so.0")` (Q3). |
| User Choices (Q1–Q4) | Public repo `ycftbwc/SlipperSteve`; `hit_delay_fix` (default `false`) & `item_scroller_ticks_per_click` (default `1`) configurable; hit/block synthesized sound cues enabled (`--no-audio` toggle); random username (`Slipper_<6 hex>`), overridable via `--user`. | Matches user's `yenimc/instances/pvp` profile (`89°` static FOV, vanilla `1.0` sensitivity GCD, fullscreen, VSync off). |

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

### Milestone 6 (`269da3a`, CI `50101968446`, 390,056 B)
- **Mock E2E `--auto-combat` (`mock_server_189.py`, port `25576`, 4s)**: `[auto-combat] PASS (aimed eid=200 dist=2.31, C0A->C02 sent, S1A hurt_ticks=10)` — server confirmed exact `combat_seq=[('C0A',), ('C02', 200, 1)]`, `entities=2`, `swings=1`, `attacks=1`, **994.9 FPS avg**, 405.7 1% low, `p50=0.988 ms`, RSS `68.11 MiB`.
- **Live `mc.universocraft.com:25565` (7s)**: `rx=115 tx=144`, **1710.1 FPS avg**, 428.6 1% low, `p50=0.563 ms`, RSS `52.66 MiB`.

### Milestone 7 (`bcb430e`, CI `50103203564`, 440,792 B)
| Scenario | Avg FPS | 1% Low | p50 ms | p99 ms | CPU ms | GPU ms | Launch ms | RSS MiB |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Mock E2E `--auto-combat` (`25577`, 4s) | **1010.5** | 418.4 | 0.961 | 1.255 | 0.288 | 0.842 | 136.51 | 68.19 |
| Mock E2E `--auto-menu-test` (`25578`, 5s) | **1320.2** | 407.6 | 0.767 | 1.309 | 0.241 | 0.654 | 105.78 | 72.96 |
| Live `play.pika-network.net:25565` (`entities=28`, 5s) | **2551.6** | 641.9 | 0.330 | 0.760 | 0.120 | 0.314 | 114.25 | 54.98 |
| Live `mc.universocraft.com:25565` (7s) | **1249.3** | 509.9 | 0.900 | 1.058 | 0.144 | 0.671 | 113.12 | 55.11 |
| Live `play.jartexnetwork.com:25565` (`entities=28`, 5s) | **1357.6** | 291.6 | 0.723 | 2.112 | 0.159 | 0.602 | 144.24 | 55.05 |
| M1 bare benchmark (`--chunks 0`, 3s) | **2322.8** | 682.4 | 0.502 | 0.567 | 0.099 | 0.401 | 78.73 | 49.92 |
| M1 8-chunk (`--chunks 8`, 3s standalone) | **1057.1** | 502.0 | 0.778 | 1.379 | 0.142 | 0.920 | 155.21 | 53.25 |
| M1 8-chunk (`--chunks 8`, 5s vs `--hud` 5s) | 828.1 / 822.9 | 456.5 / 323.7 | 1.168 / 1.234 | 1.461 / 2.190 | 0.147 / 0.164 | 1.176 / 1.152 | 157.48 / 127.08 | 53.43 / 53.36 |

- **Mock M7 verification**: `[auto-combat] PASS (aimed eid=200 dist=2.31, C0A->C02 sent, S1A hurt_ticks=10, tab=2 sidebar=2 actionbar="Combat Ready" audio=1)`, `combat_seq=[('C0A',), ('C02', 200, 1)]`, `ping=12ms`.
- **ABI & Audio Cue audit (`ldd bin/slippersteve`)**: Zero `libX11`, `libGLX`, `libGL.so`, or `libpulse` link dependencies; `audio=1` opened PulseAudio/PipeWire cue stream cleanly via `dlopen("libpulse-simple.so.0")`.
- **Live entity + HUD verification**: Decoded `entities=28` on both `play.pika-network.net:25565` and `play.jartexnetwork.com:25565`, `tab=1` on all 3 live servers, and full HUD overhead on 8-chunk arena was `+0.017 ms` CPU (`0.147 ms` -> `0.164 ms`).

### PvP UX, Item Texture Atlas & Sprint Polish (`2d4ed19`, CI `50109704619`, 458,264 B)
- **Changes**: Keystrokes widget hidden by default (`--keystrokes` to show) + clean headers with no keybind hints; transparent chat wrapped strictly left of 1st hotbar slot; scoreboard sidebar disabled by default (`F7` or `--scoreboard` toggles, compact `0.75x` scale, numbers hidden unless `--scoreboard-numbers`); `ItemTextureAtlas` (`256×256` RGBA8 `uItemTex`, **160** pack/jar icons loaded + procedural fallbacks); Always Sprint ON by default (`--no-always-sprint` to start off, `F` toggles ToggleSprint, `Ctrl` holds sprint).
- **Mock E2E `--auto-combat` (`25579`, 4s)**: `item_icons=160`, `[auto-combat] PASS`, **996.4 FPS avg**, 418.4 1% low, `p50=0.984 ms`, RSS `71.57 MiB`.
- **Mock E2E `--auto-menu-test` (`25580`, 5s)**: `item_icons=160`, `[auto-menu] PASS`, **1314.5 FPS avg**, 442.7 1% low, `p50=0.761 ms`, launch `125.46 ms`, RSS `73.47 MiB`.
- **Live `play.pika-network.net:25565` (5s)**: `entities=28`, `item_icons=160`, **1892.8 FPS avg**, `p50=0.440 ms`, launch `128.45 ms`, RSS `57.97 MiB`.
- **M1 8-chunk regression (`--chunks 8`, 3s standalone)**: **1105.0 FPS avg**, 441.1 1% low, `p50=0.751 ms`, CPU `0.141 ms`, launch `126.57 ms`, RSS `53.55 MiB`.

### PvP UX Polish #2: Armor HUD, CLI Flags, Wayland Pointer Auto-Lock & Software Cursor, Non-Hitbox Block Culling (`7dfacaa`, CI `50115365742`, 465,912 B)
- **Changes**: Armor HUD (left-edge worn tiles + HP armor bar) hidden by default (`--armor-hud` opt-in); full `--flag=val` + symmetric `--no-*` + `--port`/`-p`/`--server`/`-c`/`connect` CLI parsing + proper exit codes (`0` help, `1` error) + clean `--menu`/`--connect` interaction with other flags; automatic Wayland pointer lock on connect/spawn/UI-close while respecting `ESC` pause unlock and keeping `--menu` unlocked on launch; crisp pixel-art software arrow cursor rendered when unlocked (`HudRenderer::push_cursor`) with compositor cursor suppressed inside window; non-hitbox & flat decoration blocks (`171` carpet, `50` torch, `78:0` 0-layer snow, open fence gates `107/183..187` with `meta&4`, `93/94/149/150` diodes, `111` lilypad, `119` end_portal, `127` cocoa, `140` flower_pot, `144` skull, `176/177` banners) culled to `BLK_KIND_AIR` while preserving vanilla `collision.cpp` physics bounds.
- **CLI flag checks**: `--help` exit `0`; `--bogus-flag` exit `1`; `--menu --windowed --fov=89 --no-audio` (**1489.5 FPS avg**, `launch=131.56 ms`); `--menu --connect=play.pika-network.net` (**868.7 FPS avg**).
- **Mock E2E combined-flag verification**:
  - `connect 127.0.0.1:25598 --hit-delay-fix --no-armor-hud --auto-combat`: `[auto-combat] PASS`, **835.4 FPS avg**, 444.0 1% low, `entities=2`, RSS `69.84 MiB`.
  - `--connect=127.0.0.1:25599 --windowed --no-keystrokes --auto-menu-test`: `[auto-menu] PASS`, **856.0 FPS avg**, RSS `73.64 MiB`.
- **Live `play.pika-network.net:25565` (5s)**: `state=3`, `entities=28`, `quads=6`, `pack_textures=97`, **1395.7 FPS avg**, `p50=0.722 ms`, launch `126.96 ms`, RSS `57.89 MiB`.
- **M1 8-chunk regression (`--chunks 8`, 3s)**: **816.0 FPS avg**, 387.9 1% low, `p50=1.202 ms`, launch `268.14 ms`, RSS `53.64 MiB`; `AVX_COUNT=0` verified via `objdump -d`.

### Complete 1.8.9 PvP Gameplay, Hit-Reg, Knockback & Render-Scale Fix (`3416a7f`, CI `50123627386`, 506,328 B)
- **Changes**: Fixed `--render-scale < 1.0` missing HUD and entity viewport/depth mismatch (`GL_RGBA8` FBO texture + fullscreen blit shader + `begin_world_pass`/`end_world_pass` wrapping `EntityRenderer`); fixed choppy knockback/speed sync (`S20 EntityProperties` VarInt EID, removed `S39` `generic.movementSpeed` overwrite, full sprint/effect reset on spawn); fixed PvP hit-registration (`bounding_box_at(alpha)` interpolated hitboxes, attackable invisible players, `consume_mouse_delta` before clicks/ticks, snap large teleports `>10` blocks); added 1.8.9 block breaking (`block_break_damage_per_tick`, held LMB tick progress + `C07` start/abort/finish + `ench` Efficiency NBT parsing + Haste/Fatigue); expanded `kKnownItems` & `512×256` `ItemTextureAtlas` (**336** icons loaded) + right-click handling for bows, golden apples, food, potions, milk, sword blocking, pearls/rods/throwables, buckets, fireballs, interactive blocks; culled fire (`51`) and portal (`90`) to `BLK_KIND_AIR` (`101` iron bars translucent); added crosshair break/bow/eat progress bar.
- **Exact user command (`--chunks=4 --render-scale=0.8 --fov=90 --hit-delay-fix --always-sprint --sens=0.8 --fullscreen --menu`)**: `item_icons=336`, `Server Switcher ready (6 entries)`, **446.1 FPS avg**, `launch=964.90 ms`, RSS `58.54 MiB`.
- **Scaled live `play.pika-network.net:25565` (`--chunks=4 --render-scale=0.8`)**: `state=3`, `entities=28`, `quads=6`, **592.9 FPS avg**, `launch=200.37 ms`, RSS `58.33 MiB`.
- **Mock E2E (`tools/mock_server_189.py`) at `render-scale=0.8` & `1.0`**:
  - `--auto-combat` (`25601` / `25602`): `[auto-combat] PASS`, **710.4 FPS** (`0.8`) / **799.9 FPS** (`1.0`).
  - `--auto-menu-test` (`25603` / `25604`): `[auto-menu] PASS`, **673.4 FPS** (`0.8`) / **887.2 FPS** (`1.0`).
- **M1 8-chunk regression (`--chunks 8`, 3s) & ABI/AVX audit**: **383.2 FPS avg**, `cpu=0.143 ms`, RSS `53.97 MiB`, `ldd` clean, `AVX_COUNT=0`.

### Coordinates Toggle, Exhaustive Non-Movement Block Culling, Pillaring Prediction & 1.8.9 PvP Tick Sync (`ea5c222`, CI `50129056076`, 511,400 B)
- **Changes**: Hid XYZ coordinates from all HUD strips by default (`show_coords = false`, opt in with `--coords` / `--no-coords`); added exhaustive `block_affects_movement(state)` sweep in `BlockPalette::init_defaults` + `load_from_local_packs` culling all non-movement blocks (`id >= 198`, foliage/crops/vines, and `0`-/`1`-layer snow `78:0..1`) to `BLK_KIND_AIR`; implemented client-side block placement prediction (`compute_placement_target`, `predicted_placed_state`, `can_place_solid_block_at` checking player + entity AABBs, immediate `world.set_block_state` + hotbar decrement on place and immediate break clear) so jumping/pillaring lands on predicted blocks without anti-cheat desync; synchronized PvP clicks and physics to vanilla 1.8.9 `runTick` order (`queue_left_click`/`queue_right_click` -> held use/dig -> physics -> entities), fixed `on_attack_hit()` sprint-reset to persist across the tick (`attack_sprint_reset_`), allowed water sprinting parity, added entity yaw/head-yaw interpolation (`interpolated_yaw`/`interpolated_head_yaw`), and wired tick-queued hit/crit audio cues.
- **Mock E2E (`tools/mock_server_189.py`) at `render-scale=0.8`**:
  - `--auto-combat` (`25611`): `[auto-combat] PASS`, **988.3 FPS avg**, 254.7 1% low, `p50=0.955 ms`, launch `126.19 ms`, RSS `61.50 MiB`.
  - `--auto-menu-test` (`25612`): `[auto-menu] PASS`, **875.2 FPS avg**, 289.3 1% low, `p50=1.208 ms`, launch `127.52 ms`, RSS `61.62 MiB`.
  - `--auto-walk` (`25572`): walked cleanly with `0` setbacks, `entity_actions=[3, 4]`.
- **Live `play.pika-network.net:25565` (`--chunks=4 --render-scale=0.8 --fov=90 --hit-delay-fix --always-sprint --sens=0.8`)**: `state=3`, `entities=28`, `quads=6`, `setbacks=0`, **1273.5 FPS avg**, 354.6 1% low, `p50=0.785 ms`, launch `175.35 ms`, RSS `58.42 MiB`.
- **M1 8-chunk regression (`--chunks 8`, 3s) & AVX audit**: **1349.9 FPS avg**, 610.4 1% low, `p50=0.725 ms`, CPU `0.136 ms`, launch `122.96 ms`, RSS `54.12 MiB`, `AVX_COUNT=0`.

### Exact-Hitbox Blobbies, 1.8.9 Protocol 47 & Physics Parity, Aggressive Caching, Prediction & Hit-Reg (`f36436a`, CI `50140047241`, 535,688 B)
- **Changes**:
  - **Exact-Hitbox Blobbies** (`src/render/entity_renderer.cpp`): Axis-aligned `0.60×1.80×0.60` player silhouettes (torso + head, sneaking tint without shrinking hitbox), eye-height visor (`1.54f`/`1.62f`), held item still rendered on invisible players, and axis-aligned `2*half_width × height × 2*half_width` mobs/items/projectiles.
  - **Aggressive Runtime & Disk Caching**: 4-slot `ChunkWorld` pointer cache (`chunk_world.hpp/.cpp`), 4096-entry `StaticCollisionTable` + stack `SmallBoxList` (`collision.hpp/.cpp`, `combat.cpp`), `ItemTextureAtlas::fast_slot_[512]` (`item_atlas.hpp/.cpp`), and atomic XDG binary caches (`src/core/disk_cache.hpp`, `src/render/shader_cache.hpp`) for `palette_v2.bin`, `item_atlas_v2.bin`, and `sh_*.bin` GL program binaries (`glProgramBinary`).
  - **Vanilla 1.8.9 Physics & Protocol 47 Parity** (`keenable-search` audit of MCP 1.8.9 Java sources): **0-tick** ToggleSprint + vanilla `on_attack_hit()` `0.6×` damping, 1-tick lagged `jumpMovementFactor`, 20-tick `positionUpdateTicks` heartbeat, exact water/lava AABB + swim-hop `0.30000001192092896`, soul sand `doBlockCollisions`, `[-90, 90]` pitch clamp, `C02 INTERACT_AT`, `[0, 16]` `C08` cursor offsets, `ItemBucket` `C08(-1,-1,-1,255)`, `C07` `dig_progress=0` + abort face `0`, tick-queued releases, `S32` window check, `C19 DECLINED`, signed entity pitch, and cobweb/ladder/Ghast fireball raycasting.
  - **Prediction & Hit-Reg Hardening**: `PendingBlockEdit` ring with `S22`/`S23` & 16-tick auto-reconciliation, stairs/log/double-slab placement prediction, bucket/throwable/food/potion/Infinity-bow consumption prediction, instant melee hurt-flash prediction, `NetClient::send_packet_pair` atomic TCP flush (`C0A+C02`, `C02 INTERACT_AT+INTERACT`, `C08+C0A`, `C0A+C07`), 4-click/tick LMB drain, and click-frame aim/alpha reconciliation under strict `3.0` survival reach.
- **Cold vs Warm Cache Launch (`abb9eb3` / `f36436a`, `--menu`)**: Cold `4337.44 ms` (`58.07 MiB` RSS) → Warm **94.92 ms** (**45.7× faster**), **1591.6 FPS avg**, **49.86 MiB** RSS (`palette_v2.bin`, `item_atlas_v2.bin`, 4 `sh_*.bin` files in `~/.cache/slippersteve`).
- **Mock E2E (`tools/mock_server_189.py`) at `render-scale=0.8`**:
  - `--auto-combat` (`25624`): `[auto-combat] PASS`, `combat_seq=[('C0A',), ('C02', 200, 1)]`, **630.0 FPS avg**, `461.0` 1% low, `launch=101.59 ms`, RSS `52.84 MiB`.
  - `--auto-menu-test` (`25625`): `[auto-menu] PASS`, `menu_clicks=[(1, 11, 0, 1, 0, 355)]`, `setbacks=0`, **742.0 FPS avg**, `launch=109.40 ms`, RSS `54.11 MiB`.
  - `--auto-walk` (`25626`): `pos_moves=63`, `entity_actions=[3, 4]`, `setbacks=0`, **655.8 FPS avg**, `launch=119.21 ms`, RSS `52.85 MiB`.
- **Live `play.pika-network.net:25565` (`--chunks=4 --render-scale=0.8 --fov=90 --hit-delay-fix --always-sprint --sens=0.8`)**: `state=3`, `entities=28`, `quads=6`, `setbacks=0`, **1780.3 FPS avg**, `p50=0.406 ms`, `51.42 MiB` RSS.
- **M1 8-chunk regression (`--chunks 8`, 3s) & ABI/AVX audit**: **793.7 FPS avg**, `327.3` 1% low, `p50=1.248 ms`, `cpu=0.179 ms`, `launch=185.21 ms`, `48.03 MiB` RSS, `ldd` clean, `AVX_COUNT=0`.

### Maximum Legit 1.8.9 Hit-Reg & Anti-Cheat Parity (`e4dfa20`, CI `50243411192`, 538,216 B)
- **Changes**:
  - **Linux Low-Latency TCP & Atomic Tick Batching** (`src/net/net_client.hpp/.cpp`, `src/game/session.cpp`): Added `IP_TOS=IPTOS_LOWDELAY` (`IPV6_TCLASS`), `TCP_QUICKACK` on connect and re-armed on `recv`, plus `NetClient::send_packet_batch` flushing `[C0B sprint?, C0B sneak?, C03..C06]` atomically in a single TCP segment.
  - **GrimAC `PacketOrderI` Vanilla `runTick` Ordering & Server-Visible Aim Reconciliation** (`src/game/session.hpp/.cpp`): Enforced exact `Minecraft.runTick` separation between `isUsingItem()` (`C07(5)` release defers queued LMB cleanly to next tick without `C07(5)+C02` same-tick cancellation), queued LMB attacks (`C0A+C02` before deferred `C07(1)` dig abort), RMB/block-hit repeat, and held block-dig controller; removed unsent intermediate click `yaw`/`pitch` from reconciliation so only server-visible `(physics.yaw/pitch)` and `(last_reported_yaw/pitch)` are ever used.
  - **Exact Vanilla `EntityRenderer.getMouseOver` in Double Precision** (`src/game/combat.hpp/.cpp`, `src/main.cpp`): Added `raycast_world_block_d`, `raycast_combat_d`, and `interpolated_eye_d`; handled `isVecInside` (`dist=0.0`), `+1.0` fireball vs `+0.1` player/mob `getCollisionBorderSize()`, and vanilla `3.0..4.5` beyond-reach entity occlusion turning blocks behind an opponent into `MISS`.
  - **Dead Entity Exclusion, EID Reuse Reset, Vanilla `S18` Threshold & Fireball Hitbox** (`src/game/entities.hpp/.cpp`, `src/render/entity_renderer.cpp`): Ignored `dead` entities (`S1A status=3` or `S1C` health `<= 0.0f`) in both raycast and `EntityRenderer`; reset full `Entity` state on `S0C`/`S0F`/`S0E` EID reuse; matched `NetHandlerPlayClient.handleEntityTeleport` (`0.03125/0.015625/0.03125`) small-delta threshold; set exact Ghast fireball (`1.0×1.0`) and Small Fireball (`0.3125×0.3125`) dimensions.
- **Verification**:
  - **CI (`test-asan` + `build-release`)**: Passed all 11 test suites (including 6 new hit-reg unit checks in `tests/test_core.cpp`), `ldd` clean, `AVX_COUNT=0`.
  - **Warm `--menu` (`--chunks=4 --render-scale=0.8 --fov=90 --hit-delay-fix --always-sprint --sens=0.8 --fullscreen --menu`)**: **1495.1 FPS avg**, `520.1` 1% low, `p50=0.634 ms`, `launch=106.14 ms`.
  - **Mock E2E (`tools/mock_server_189.py`) at `render-scale=0.8`**: `--auto-combat` PASS (`combat_seq=[('C0A',), ('C02', 200, 1)]`, `setbacks=0`, **963.1 FPS avg**, `launch=96.88 ms`); `--auto-menu-test` PASS (`setbacks=0`, **1591.3 FPS avg**, `launch=95.28 ms`); `--auto-walk` PASS (`pos_moves=97`, `entity_actions=[3, 4, 0, 1]`, `setbacks=0`, **700.8 FPS avg**, `launch=111.03 ms`).
  - **Live `play.pika-network.net:25565` (`--chunks=4 --render-scale=0.8 --fov=90 --hit-delay-fix --always-sprint --sens=0.8`)**: `state=3`, `entities=28`, `quads=6`, `setbacks=0`, **1290.9 FPS avg**, `p50=0.746 ms`, `launch=127.93 ms`.
  - **M1 8-chunk benchmark (`--benchmark --chunks 8 --seconds 3.0`)**: **864.8 FPS avg**, `446.4` 1% low, `p50=1.126 ms`, `cpu=0.146 ms`, `mesh=20.03 ms`, `launch=188.75 ms`, RSS `82.97 MiB`.

### Ceiling Legit 1.8.9 Hit-Reg: Whole-Tick TCP Coalescing, `S20`/KB19 Fix, `Reach.java` Parity & Hitmarker (`e8084e8`, CI `50246103497`, 539,416 B)
- **Changes**:
  - **Whole-Tick Atomic TCP Coalescing & Zero-Waste `epoll_ctl`** (`src/net/net_client.hpp/.cpp`, `src/game/session.cpp`): Added `NetClient::ScopedTxBatch` (`begin_tx_batch`/`end_tx_batch`) wrapping each 20 TPS tick in `GameSession::update()` so `C0A`/`C02`/`C08`/`C07`/`C0B`/`C03..C06`/`C0E` flush together in one atomic `send()` (eliminating Wi-Fi tick-split ghost hits while keeping `S32->C0F`/`S08->C06` immediate); gated `epoll_ctl` on `want_write != prev_want_write`.
  - **`S20` Potion Double-Multiplication Fix & Knockback Enchant Slowdown** (`src/game/inventory.hpp/.cpp`, `src/physics/player_physics.hpp/.cpp`): Skipped vanilla Speed (`91aeaa56-...`) and Slowness (`7107de5e-...`) modifier UUIDs in `apply_attributes_packet` while keeping custom server modifiers; parsed NBT `ench` Knockback (`id=19`) -> `has_knockback_enchant` and applied `0.6×` velocity damping in `on_attack_hit(true)`.
  - **GrimAC 1.8 `possibleLookDirs`, Spectator Exclusion & `S2B` Gamemode Sync** (`src/net/protocol47.hpp`, `src/game/entities.hpp`, `src/game/hud_state.hpp/.cpp`, `src/game/combat.cpp`, `src/render/entity_renderer.cpp`, `src/game/session.cpp`): Restricted fallback click-aim check to GrimAC 1.8 `possibleLookDirs` `(yaw, pitch)` / `(lastYaw, pitch)`; excluded `S38 gamemode=3` spectators in `raycast_combat_d` and `EntityRenderer`; added `kS_ChangeGameState` (`0x2B`, `reason=3`) gamemode updates.
  - **Bit-Exact 1.8.9 Mouse GCD & Crosshair Hitmarker** (`src/core/config.hpp`, `src/render/hud_renderer.hpp/.cpp`, `src/main.cpp`): Replaced `quantize_vanilla_mouse` application with exact float/double `EntityRenderer`/`Entity.setAngles` arithmetic (`apply_vanilla_mouse_delta`) and added 8-quad `HudRenderer::push_hitmarker` on hit/crit flash (0 extra draw calls).
- **Verification**:
  - **CI (`test-asan` + `build-release`)**: Passed all 11 test suites (including mouse GCD, `S20` potion UUID skip, `id=19` Knockback NBT + damping, and `S38` spectator exclusion tests), `ldd` clean, `AVX_COUNT=0`.
  - **Warm `--menu` (`--chunks=4 --render-scale=0.8 --fov=90 --hit-delay-fix --always-sprint --sens=0.8 --fullscreen --menu`)**: **911.3 FPS avg**, `393.7` 1% low, `p50=1.103 ms`, `launch=106.93 ms`, RSS `48.92 MiB`.
  - **Mock E2E (`tools/mock_server_189.py`, `render-scale=0.8`)**: `--auto-combat` PASS (`combat_seq=[('C0A',), ('C02', 200, 1)]`, `setbacks=0`, **883.0 FPS avg**, `launch=101.98 ms`); `--auto-menu-test` PASS (`menu_clicks=[(1, 11, 0, 1, 0, 355)]`, `setbacks=0`, **841.5 FPS avg**); `--auto-walk` PASS (`pos_moves=97`, `entity_actions=[3, 4, 0, 1]`, `setbacks=0`, **676.9 FPS avg**).
  - **Live `play.pika-network.net:25565` (`--chunks=4 --render-scale=0.8 --fov=90 --hit-delay-fix --always-sprint --sens=0.8`)**: `state=3`, `entities=28`, `quads=6`, `setbacks=0`, **1200.3 FPS avg**, `p50=0.770 ms`, `launch=148.93 ms`, RSS `50.41 MiB`.
  - **M1 8-chunk benchmark (`--benchmark --chunks 8 --seconds 3.0`)**: **808.7 FPS avg**, `348.5` 1% low, `p50=1.173 ms`, `cpu=0.173 ms`, `mesh=29.03 ms`, `launch=252.52 ms`, RSS `47.22 MiB`.

### Deep Latency, Hitbox & Physics Parity for Best Hit-Reg (`d1760aa`, CI `50247075306`, 538,664 B)
- **Changes**:
  - **Pre-Poll GPU Fence Synchronization** (`src/render/world_renderer.hpp/.cpp`, `src/main.cpp`): Exposed `WorldRenderer::wait_next_frame_slot()` and moved the ring-slot `N-2` fence wait before `window.poll_events()` so raw pointer deltas, LMB clicks, and 20 TPS ticks sample fresh hardware input right before submission.
  - **O(1) `rx_queue_` Vector Swap & `SO_PRIORITY=6`** (`src/net/net_client.hpp/.cpp`): Replaced `std::deque` per-item queue popping with `std::vector` O(1) `swap` in both `drain_incoming` and `EPOLLIN` batching, plus `SO_PRIORITY = 6` on the TCP socket alongside `TCP_NODELAY`, `TCP_QUICKACK`, and `IPTOS_LOWDELAY`.
  - **Exact 1.0-Tall Fence/Wall/Gate Raycast Selection & Standalone Pane `+` Cross** (`src/game/combat.cpp`, `src/physics/collision.cpp`): Capped block selection boxes at `by + 1.0` in `raycast_world_block_d` while keeping `1.5`-tall movement collisions (letting you hit over fences cleanly); emitted both X-bar and Z-bar collision boxes for unconnected glass panes / iron bars.
  - **Blindness Sprint Guard & Dynamic Mob `S1C` Hitboxes** (`src/physics/player_physics.hpp/.cpp`, `src/game/session.cpp`, `src/game/entities.cpp`): Disabled sprinting when `Potion.blindness` (`eff == 15`) is active; parsed `S1C` metadata for Baby Zombies/PigZombies (`idx=12`), Wither Skeletons (`idx=13`), and variable-size Slimes/Magma Cubes (`idx=16`).
- **Verification**:
  - **CI (`test-asan` + `build-release`)**: Passed all 11 test suites (including unconnected iron bar `+` cross, Blindness sprint block, 1.0-tall fence raycast over-shot, and Baby Zombie / Slime `S1C` scaling), `ldd` clean, `AVX_COUNT=0`.
  - **Warm `--menu` (`--chunks=4 --render-scale=0.8 --fov=90 --hit-delay-fix --always-sprint --sens=0.8 --fullscreen --menu`)**: **1466.1 FPS avg**, `361.6` 1% low, `p50=0.657 ms`, `cpu=0.118 ms`, `launch=95.91 ms`, RSS `49.15 MiB`.
  - **Mock E2E (`tools/mock_server_189.py`, `render-scale=0.8`)**: `--auto-combat` PASS (`combat_seq=[('C0A',), ('C02', 200, 1)]`, `setbacks=0`, **938.8 FPS avg**, `launch=112.78 ms`); `--auto-menu-test` PASS (`menu_clicks=[(1, 11, 0, 1, 0, 355)]`, `setbacks=0`, **1031.2 FPS avg**, `launch=99.81 ms`); `--auto-walk` PASS (`pos_moves=97`, `entity_actions=[3, 4, 0, 1]`, `setbacks=0`, **671.5 FPS avg**, `launch=122.92 ms`).
  - **Live `play.pika-network.net:25565` (`--chunks=4 --render-scale=0.8 --fov=90 --hit-delay-fix --always-sprint --sens=0.8`)**: `state=3`, `entities=28`, `quads=6`, `setbacks=0`, **1255.5 FPS avg**, `p50=0.789 ms`, `cpu=0.160 ms`, `launch=154.20 ms`, RSS `50.68 MiB`.
  - **M1 8-chunk benchmark (`--benchmark --chunks 8 --seconds 3.0`)**: **831.8 FPS avg**, `400.5` 1% low, `p50=1.152 ms`, `cpu=0.154 ms`, `mesh=31.78 ms`, `launch=272.09 ms`, RSS `47.30 MiB`.

### Performance Optimization Push (`d1760aa` -> `f16889f`, Rounds 1–5, CI `50253966296`, 543,048 B)
- **Changes (Kept)**:
  - **64-Frame GPU Query Sampling, Pre-Baked Face Shading, Tight Frustum/Face Bucketing & Flat Varyings** (`src/render/world_renderer.hpp/.cpp`, `src/render/frustum.hpp`, `src/render/hud_renderer.cpp`, `src/render/entity_renderer.cpp`): Eliminated per-frame `GL_TIME_ELAPSED` `PIPE_CONTROL` stalls, added branchless `section16_visible()` (`d_ext8`), partitioned sections into `FaceBuckets` with min/max plane visibility + adjacent visible bucket coalescing, pre-baked `kFaceShade` on CPU, disabled `GL_DITHER`, added FBO/default-FBO attachment invalidation (`glInvalidateNamedFramebufferData`), and marked constant fragment inputs `flat`.
  - **Unified `kInFlight = 3` Ring, Wayland Fast-Path & Full-LTO Build** (`src/main.cpp`, `src/platform/wayland_window.cpp`, `.github/workflows/ci.yml`): Unified World/HUD/Entity on 3 in-flight fence slots, trimmed redundant GL binds, added `POLLIN` fast-path + deferred `wl_display_flush` in `poll_events()`, packed `HudQuad` from 40 B to 32 B (`packUnorm2x16`), and enabled `-flto=full -fno-math-errno -fno-trapping-math -Wl,--gc-sections -Wl,--icf=safe`.
  - **Hardware Vertex Fetch (`VF`) Zero-SSBO Instanced Pipelines** (`src/render/gl_loader.hpp`, `src/render/world_renderer.hpp/.cpp`, `src/render/hud_renderer.cpp`, `src/render/entity_renderer.cpp`): Replaced EBO + SSBO vertex pulling with hardware `VF` instanced `GL_TRIANGLE_STRIP` (`count=4`, `divisor=1`) across World (`16 B` `GpuQuad`), HUD (`32 B` `HudQuad`), and Entity (`EntityBoxGPU`) renderers plus 40 B L1d-compact `cull_hot_`, eliminating every `sends.hdc1` buffer pull.
- **Reverted During Profiling**:
  - `OriginUBO` + 6-face MDI split & `glBlitNamedFramebuffer` (`BLORP`) tested in Round 2 (`321372f`) regressed 8-chunk/scale-0.8 by `-21.9%` to `-33.9%` (`OriginUBO` dynamic indexing compiled to `876` cyc `sends.smpl ld` and broke front-to-back HiZ order) — reverted in Round 3 (`b21d05f`).
- **UHD 605 Shader Progression (`INTEL_DEBUG=vs,fs`)**:
  - **World VS**: `127 inst / 432 cyc / 4 sends (2x hdc1, 2x urb)` -> **`61 inst / 254 cyc / 2 sends (0x hdc1, 2x urb)`**
  - **World FS**: `5 inst / 30 (SIMD8), 46 (SIMD16) cyc / 4 pln` -> **`5 inst / 18 (SIMD8), 26 (SIMD16) cyc / 0 pln`** (`flat_inputs=0x1`)
  - **HUD VS**: `44 inst / 228 cyc / 6 sends (3x hdc1)` -> **`38 inst / 150 cyc / 3 sends (0x hdc1)`**
- **Cumulative Before (`d1760aa`) vs After (`f16889f`) Sustained 6W PL1 (`A/B/A/B`, 5s warmup, live `gt_act_freq_mhz`)**:
  - `Scenario A (--chunks 8)`: `802.4 FPS` (`203.6 MHz`, `331.0` 1% low, `p50=1.147 ms`, `cpu=0.169 ms`, `gpu=1.213 ms`) -> **`974.1 FPS`** (`217.9 MHz`, `470.9` 1% low, `p50=0.998 ms`, `cpu=0.110 ms`, `gpu=0.998 ms`) | **+21.41% raw (+13.44% clk-norm)**
  - `Scenario B (--chunks 8 --hud)`: `816.2 FPS` (`219.6 MHz`, `425.5` 1% low, `p50=1.174 ms`, `cpu=0.155 ms`, `gpu=1.165 ms`) -> **`897.9 FPS`** (`200.0 MHz`, `327.4` 1% low, `p50=1.073 ms`, `cpu=0.134 ms`, `gpu=1.054 ms`) | **+10.00% raw (+20.81% clk-norm)**
  - `Scenario C (--chunks 4 --render-scale 0.8 --hud)`: `885.7 FPS` (`226.8 MHz`, `378.1` 1% low, `p50=1.078 ms`, `cpu=0.213 ms`, `gpu=1.070 ms`) -> **`938.2 FPS`** (`221.4 MHz`, `325.8` 1% low, `p50=0.972 ms`, `cpu=0.106 ms`, `gpu=1.004 ms`) | **+5.93% raw (+8.50% clk-norm)**
  - `Scenario D (--chunks 12)`: `783.3 FPS` (`232.7 MHz`, `322.5` 1% low, `p50=1.230 ms`, `cpu=0.168 ms`, `gpu=1.237 ms`) -> **`937.1 FPS`** (`219.6 MHz`, `453.8` 1% low, `p50=1.032 ms`, `cpu=0.118 ms`, `gpu=1.054 ms`) | **+19.63% raw (+26.77% clk-norm)**
  - `Scenario E (--chunks 0 bare ceiling)`: `1936.9 FPS` (`212.5 MHz`, `p50=0.534 ms`, `cpu=0.103 ms`, `gpu=0.482 ms`) -> **`1905.2 FPS`** (`205.4 MHz`, `p50=0.534 ms`, `cpu=0.084 ms`, `gpu=0.494 ms`) | **-1.64% raw (+1.78% clk-norm)**
  - **Cool-turbo `--chunks 8` peak** (`max=500 MHz`, `avg=403.6 MHz`): **1259.0 FPS avg**, `p50=0.674 ms`, `cpu=0.140 ms`, `gpu=0.747 ms`, `launch=110.85 ms`, `47.60 MiB` RSS.
- **E2E, Live & ABI Verification (`f16889f`)**:
  - `ldd` clean, `CLEAN_AVX_COUNT=0`.
  - Mock E2E (`tools/mock_server_189.py`): `--auto-combat` PASS (`combat_seq=[('C0A',), ('C02', 200, 1)]`, `setbacks=0`, **885.4 FPS avg**); `--auto-menu-test` PASS (`menu_clicks=[(1, 11, 0, 1, 0, 355)]`, `setbacks=0`, **959.4 FPS avg**); `--auto-walk 1.5` PASS (`pos_moves=34`, `entity_actions=[3, 4]`, `setbacks=0`, **855.4 FPS avg**).
  - Live `play.pika-network.net:25565`: `state=3`, `entities=28`, `quads=6`, `setbacks=0`, **1753.9 FPS avg**, `launch=124.68 ms`, `48.26 MiB` RSS.

### Deep Performance Push (`f16889f` -> `227d9a4`, Rounds 6–9, CI `50260370352`, 547,064 B)
- **Changes (Kept)**:
  - **Wayland Opaque Region, `XRGB8888` (`XR24`, `AUX_CCS_E`) `EGLConfig` & `EGL_BUFFER_DESTROYED`** (`src/platform/wayland_window.cpp`): Replaced `eglChooseConfig` `[0]` (`B10G10R10A2_UNORM`, `AUX_NONE`) with exact `8/8/8/0` `D24S0` `XRGB8888` (`ISL_FORMAT_B8G8R8X8_UNORM`, enabling Gen9 `AUX_CCS_E` lossless RT compression and direct 8-bit scanout), declared `wl_surface_set_opaque_region`, fixed `EGL_KHR_create_context_no_error` fallback order, and set `EGL_BUFFER_DESTROYED`.
  - **Unified `512×320` Single-Atlas HUD, Direct Ring Write, State Fusion & String Cache** (`src/render/gl_loader.hpp`, `src/render/hud_renderer.hpp/.cpp`, `src/render/world_renderer.hpp/.cpp`, `src/main.cpp`): Merged font, item icons, solid white texel, and single-quad pixel-art cursor into one `512×320` `RGBA8` atlas on unit 1; switched `HudQuad` to 28 B written directly into a persistent `kInFlight=3` VBO ring (`glDrawArraysInstancedBaseInstance`); fused World->HUD 2D GL state; cached `glUniform2f` and top-left info-strip `snprintf`.
  - **32 B Indexed `EntityRenderer` w/ Frustum Culling** (`src/render/entity_renderer.hpp/.cpp`, `src/main.cpp`): Shrunk `EntityBoxGPU` to 32 B (`uint8_t r,g,b,shape` w/ CPU hurt tint), replaced the 36-vert shader array with a 24-vert VBO + 36-index `uint8_t` EBO (`glDrawElementsInstancedBaseInstance`), added per-entity `Frustum::aabb_visible` culling, and eliminated the `SIMD32 FS` register spill.
  - **16 B `GpuQuad` Hardware VF Color & Octant-Coalesced `FaceBuckets`** (`src/render/world_renderer.cpp`): Unpacked `aQuad.w` via hardware VF (`aColor`, `58` inst World VS), ordered `FaceBuckets` as `{+X,+Y,+Z,-X,-Y,-Z}` (`890`/`592` -> `500` `3DPRIMITIVE`s in 8-chunk), and disabled `GL_MULTISAMPLE`.
- **Reverted During Profiling**:
  - **Round 7 (`85b9b40`, reverted `9cb6c0d`)**: 24 B pre-expanded `GpuQuad` + 2nd `corner_vbo_` cut World VS to `32 inst / 91 cyc` and `499` `3DPRIMITIVE`s, but +50% vertex bandwidth regressed Scenario B (`clk-norm -7.17%`).
  - **Probe 9A (`bff2438`, reverted `1382f96`)**: `glBlitNamedFramebuffer` (`BLORP`) on `XRGB8888 CCS_E` regressed `render-scale=0.8` by `-2.53%` (HUD) and `-23.51%` (World-only `1029.8 -> 877.5 FPS`).
- **UHD 605 Shader Progression (`INTEL_DEBUG=vs,fs,perf`)**:
  - **World VS**: `61 inst / 254 cyc` (`f16889f`) -> **`58 inst / 254 cyc / 2 sends (0x hdc1, 2x urb)`** (from original `127 inst / 432 cyc`).
  - **HUD VS / FS**: `38 inst / 150 cyc / 3 sends` & `24 inst / 1658 cyc (SIMD16) / 2x smpl` -> **`26 inst / 74 cyc / 2 sends`** & **`8 inst / 814 cyc (SIMD16) / 1x smpl`**.
  - **Entity FS**: Eliminated `SIMD32 FS compile failed: Failure to register allocate` (`0` perf warnings).
- **Cumulative Sustained 6W PL1 (`A/B/A/B`, 6s warmup, live `gt_act_freq_mhz`)**:
  - **vs Round 5 (`f16889f` -> `227d9a4`)**:
    - `Scenario A (--chunks 8)`: `950.5` (`201.7 MHz`, `gpu=1.008 ms`) -> **`1012.3 FPS`** (`216.1 MHz`, `p50=0.926 ms`, `gpu=0.576 ms`) | **+6.50% raw**
    - `Scenario B (--chunks 8 --hud)`: `927.8` (`212.5 MHz`, `gpu=1.031 ms`) -> **`1035.7 FPS`** (`233.9 MHz`, `p50=0.914 ms`, `gpu=0.548 ms`) | **+11.63% raw (+1.40% clk-norm)**
    - `Scenario C (--chunks 4 --render-scale 0.8 --hud)`: `968.4` (`242.9 MHz`, `low1=280.8`) -> **`980.8 FPS`** (`244.6 MHz`, `low1=436.1`, `cpu=0.086 ms`) | **+1.29% raw (+0.55% clk-norm)**
    - `Scenario D (--chunks 12)`: `926.0` (`216.1 MHz`, `gpu=1.046 ms`) -> **`988.6 FPS`** (`205.0 MHz`, `p50=0.931 ms`, `gpu=0.605 ms`) | **+6.76% raw (+12.53% clk-norm)**
    - `Scenario E (--chunks 0)`: `1935.4` (`200.0 MHz`, `gpu=0.488 ms`) -> **`2027.4 FPS`** (`223.2 MHz`, `p50=0.445 ms`, `gpu=0.018 ms`) | **+4.75% raw**
  - **Total vs Original Baseline (`d1760aa` -> `227d9a4`)**:
    - `Scenario A (--chunks 8)`: `836.1` (`221.0 MHz`, `p50=1.152 ms`, `cpu=0.150 ms`, `gpu=1.163 ms`) -> **`1085.0 FPS`** (`232.1 MHz`, `p50=0.873 ms`, `cpu=0.115 ms`, `gpu=0.538 ms`) | **+29.76% raw (+23.51% clk-norm, -53.7% GPU ms)**
    - `Scenario B (--chunks 8 --hud)`: `807.6` (`235.7 MHz`, `p50=1.198 ms`, `cpu=0.156 ms`, `gpu=1.175 ms`) -> **`1048.2 FPS`** (`232.1 MHz`, `low1=473.5`, `p50=0.909 ms`, `cpu=0.115 ms`, `gpu=0.544 ms`) | **+29.79% raw (+31.79% clk-norm, -53.7% GPU ms)**
  - **Cool-turbo `--chunks 8` peak** (`max=500 MHz`, `avg=346.4 MHz`): **1262.5 FPS avg**, `463.8` 1% low, `p50=0.846 ms`, `cpu=0.107 ms`, `gpu=0.493 ms`.
- **E2E, Live & ABI Verification (`227d9a4`)**:
  - `ldd` clean, `CLEAN_AVX_COUNT=0`.
  - Mock E2E (`tools/mock_server_189.py`): `--auto-combat` PASS (`setbacks=0`, **1452.4 FPS avg**, `gpu=0.570 ms`); `--auto-menu-test` PASS (`setbacks=0`, **1164.1 FPS avg**, `gpu=0.419 ms`); `--auto-walk 1.5` PASS (`setbacks=0`, **1099.1 FPS avg**).
  - Live `play.pika-network.net:25565`: `state=3`, `entities=28`, `setbacks=0`, **1777.6 FPS avg**, `p50=0.496 ms`, `gpu=0.019 ms`, `launch=112.10 ms`, `48.27 MiB` RSS.
  - Menu check (`--chunks=4 --render-scale=0.8 --fov=90 --hit-delay-fix --always-sprint --sens=0.8 --fullscreen --menu`): `rc=0`, **1039.3 FPS avg**, `launch=135.42 ms`, `46.36 MiB` RSS.

### Single-Draw World Stream & Silicon-Wall Verification (`227d9a4` -> `46aa535`, Rounds 10–13, CI `50268256429`, 542,536 B)
- **Kept — Round 10 (`1125a41`)**: Replaced `glMultiDrawArraysIndirect` + `QuadPool`/`quad_ssbo_` (24 MiB) + `glNamedBufferSubData` (`src/render/world_renderer.hpp/.cpp`) with per-section CPU `op_quads`/`tr_quads` + persistent-coherent `frame_vbo_` ring (`kMaxFrameQuads = 131072`, 6 MiB total) + contiguous octant run-coalesced `copy_buckets` + **1 single direct `glDrawArraysInstancedBaseInstance`** per pass. Verified via `INTEL_DEBUG=bat`: **`MI_LOAD_REGISTER_MEM = 0`** (down from ~1,800/frame) and `total_3DPRIMITIVE = 3` (1 world draw + 2 clear/resolve `RECTLIST`s, down from ~500).
- **Reverted Probes (UHD 605 Silicon Wall Confirmed)**:
  - **Round 11 (`9ca9a63`, reverted `cdfb4d8`)**: HiZ-culled sky triangle replacing `glClear(GL_COLOR_BUFFER_BIT)` eliminated `RECTLIST` (`4 -> 0`), but disabled Gen9 `CCS_E` fast-clear bitmasks and doubled GPU time (`0.497 -> 0.975 ms`, Scenario C `-30.64%`).
  - **Round 12A (`c333d0c`, reverted `c3dabab`)**: Unaligned 16 B `GL_SHORT x3` / `GL_UNSIGNED_BYTE x3` anchored `GpuQuad` cut World VS `58 -> 38 inst (254 -> 120 cyc)` but Gen9 VF unaligned 3-component fetches slowed GPU (`0.504 -> 0.538 ms`, Scenario B `-7.95% clk-norm`).
  - **Round 12B (`568d8fc`, reverted `4bf4952`)**: `kInFlight = 4` did not reduce swap wait and regressed B (`-1.07%`) and E (`-2.81%`).
  - **Round 13 (`a7eeb2b`, reverted `46aa535`)**: 2-quads/instance indexed `GL_TRIANGLES` (`32 B` stride, 12-byte `uint8_t` EBO, World VS `64 inst / 288 cyc`, `Instance Count: 1948`) regressed Scenario A (`-16.76% clk-norm`), B (`-14.28%`), C (`-1.79%`), and D (`-19.49%`), confirming Gen9 VF already packs non-indexed 4-vert `GL_TRIANGLE_STRIP` instances optimally.
- **Sustained 6W PL1 Verification (`A/B/A/B`, 6s warmup, live `gt_act_freq_mhz`)**:
  - **vs Round 9B (`227d9a4` -> `4bf4952`/`46aa535`)**:
    - `Scenario A (--chunks 8)`: `1056.6` (`230.4 MHz`, `gpu=0.549 ms`) -> **`1084.2 FPS`** (`202.3 MHz`, `p50=0.878 ms`, `cpu=0.143 ms`, `gpu=0.511 ms`) | **+2.61% raw (+16.86% clk-norm)**
    - `Scenario B (--chunks 8 --hud)`: `1051.7` (`217.9 MHz`, `gpu=0.538 ms`) -> **`1098.2 FPS`** (`223.2 MHz`, `p50=0.883 ms`, `cpu=0.134 ms`, `gpu=0.505 ms`) | **+4.42% raw (+1.91% clk-norm)**
    - `Scenario C (--chunks 4 --render-scale 0.8 --hud)`: `956.4` (`226.8 MHz`, `low1=312.2`, `gpu=0.984 ms`) -> **`1086.8 FPS`** (`228.6 MHz`, `low1=395.2`, `p50=0.883 ms`, `cpu=0.098 ms`, `gpu=0.869 ms`) | **+13.63% raw (+12.74% clk-norm)**
    - `Scenario D (--chunks 12)`: `1060.2` (`228.6 MHz`, `low1=453.5`, `gpu=0.571 ms`) -> **`1094.5 FPS`** (`228.6 MHz`, `low1=486.9`, `p50=0.869 ms`, `cpu=0.135 ms`, `gpu=0.542 ms`) | **+3.23% raw (+3.23% clk-norm)**
    - `Scenario E (--chunks 0)`: `2083.1` (`242.9 MHz`) -> **`2010.8 FPS`** (`235.7 MHz`, `p50=0.444 ms`, `gpu=0.018 ms`) | **-3.47% raw (-0.55% clk-norm)**
  - **Total vs Original Baseline (`d1760aa` -> `4bf4952`/`46aa535`)**:
    - `Scenario A (--chunks 8)`: `812.4` (`208.9 MHz`, `low1=320.6`, `p50=1.144 ms`, `cpu=0.171 ms`, `gpu=1.194 ms`) -> **`995.8 FPS`** (`189.3 MHz`, `low1=332.9`, `p50=0.903 ms`, `cpu=0.169 ms`, `gpu=0.558 ms`) | **+22.58% raw (+35.30% clk-norm, -53.3% GPU ms)**
    - `Scenario B (--chunks 8 --hud)`: `818.4` (`230.4 MHz`, `low1=404.3`, `p50=1.175 ms`, `cpu=0.160 ms`, `gpu=1.159 ms`) -> **`1113.6 FPS`** (`228.6 MHz`, `low1=483.5`, `p50=0.857 ms`, `cpu=0.132 ms`, `gpu=0.500 ms`) | **+36.08% raw (+37.14% clk-norm, -56.9% GPU ms)**
    - `Scenario C (--chunks 4 --render-scale 0.8 --hud)`: `865.6` (`214.3 MHz`, `low1=340.8`, `p50=1.077 ms`, `cpu=0.233 ms`, `gpu=1.089 ms`) -> **`1069.9 FPS`** (`230.4 MHz`, `low1=372.9`, `p50=0.885 ms`, `cpu=0.102 ms`, `gpu=0.873 ms`) | **+23.60% raw (+14.98% clk-norm, -56.2% CPU ms)**
    - `Scenario D (--chunks 12)`: `786.8` (`241.1 MHz`, `low1=367.1`, `p50=1.230 ms`, `cpu=0.154 ms`, `gpu=1.236 ms`) -> **`1088.8 FPS`** (`225.0 MHz`, `low1=415.6`, `p50=0.870 ms`, `cpu=0.140 ms`, `gpu=0.535 ms`) | **+38.38% raw (+48.27% clk-norm, -56.7% GPU ms)**
    - `Scenario E (--chunks 0)`: `1940.2` (`203.6 MHz`, `p50=0.532 ms`, `cpu=0.102 ms`, `gpu=0.481 ms`) -> **`2083.2 FPS`** (`226.8 MHz`, `p50=0.444 ms`, `cpu=0.079 ms`, `gpu=0.018 ms`) | **+7.37% raw (-96.3% GPU ms)**
  - **Cool-turbo `--chunks 8` peaks**: **1268.4 FPS** (3s after 5s rest, `avg=303.6 MHz`, `max=500 MHz`, `426.0` 1% low, `p50=0.816 ms`, `cpu=0.128 ms`, `gpu=0.461 ms`, `launch=84.91 ms`, `46.11 MiB` RSS) and **1734.5 FPS** (1s cool burst, `941.5` 1% low, `p50=0.567 ms`, `gpu=0.393 ms`); `--chunks 0` bare ceiling **3324.3 FPS** (`411.1 MHz`, `p50=0.226 ms`, `gpu=0.012 ms`).
- **E2E, Live & ABI Verification (`4bf4952` == `46aa535`)**:
  - `ldd` clean, `CLEAN_AVX_COUNT=0`.
  - Mock E2E (`tools/mock_server_189.py`): `--auto-combat` PASS (**1512.4 FPS avg**, `457.8` 1% low, `p50=0.638 ms`, `gpu=0.540 ms`, `setbacks=0`); `--auto-menu-test` PASS (**1201.0 FPS avg**, `p50=0.830 ms`, `gpu=0.388 ms`, `setbacks=0`); `--auto-walk 1.5` PASS (**1144.3 FPS avg**, `p50=0.864 ms`, `gpu=0.570 ms`, `setbacks=0`).
  - Live `play.pika-network.net:25565`: `state=3`, `entities=28`, `setbacks=0`, **1838.6 FPS avg**, `p50=0.496 ms`, `gpu=0.018 ms`, `launch=97.22 ms`, `48.05 MiB` RSS.
  - Menu check (`--chunks=4 --render-scale=0.8 --fov=90 --hit-delay-fix --always-sprint --sens=0.8 --fullscreen --menu`): `rc=0`, **1027.4 FPS avg**, `launch=111.75 ms`, `46.43 MiB` RSS.

### Ultra-Low Network Latency Push (`46aa535` -> `f945504`, Net Rounds 1–3, CI `50279348413`, 568,544 B)
- **Changes (Kept)**:
  - **Net Round 1 (`e77d054`/`dead948`)**: Direct zero-hop TX from main thread, `SCHED_FIFO` prio 10 + `PR_SET_TIMERSLACK=1` `io_thread`, persistent zlib `InflateCtx`/`DeflateCtx` (`Z_BEST_SPEED`), flat-arena `RxBatch` (`rx_queue_`) eliminating per-packet heap allocations, `SmallBytes`/`SmallByteWriter` (64 B SBO) in `protocol47.hpp`, causal `S32` fast-echo on `io_thread`, persistent DNS cache (`~/.cache/slippersteve/dns_cache.txt`) + Happy Eyeballs parallel IP race (`connect_parallel_candidates`), `IP_TOS=0xB8` (DSCP EF for `sch_cake` Voice tin), `SO_BUSY_POLL`, `TCP_NOTSENT_LOWAT`, `TCP_THIN_LINEAR_TIMEOUTS`/`TCP_THIN_DUPACK`, `TCP_USER_TIMEOUT=15000`, `TCP_INFO` `rtt_us`/`min_rtt_us`.
  - **Net Round 2 (`55eb91b`)**: Zero-`memset` uninitialized slab `PacketFramer` (`make_unique_for_overwrite` replacing 64 KiB/recv vector zero-fill) + stack `encode_small_uncompressed` + direct stack `send()` fast path (`send_small_or_enqueue_locked`); ignored Play packet early drop (`is_handled_play_packet`) and causal-aware `S32` bypass (`is_causal_play_packet`, allowing fast-echo past sound/particle/time/scoreboard/chat/animation packets while keeping physics/entity/block/health/inventory/spectator causality strict); lock-free `tx_pending_` + lock-free `net_state()`/`net_tcp_rtt_ms()`; `flush_tx_batch_now()` HoL flush before `S21`/`S26` chunk parsing & `on_world_reset_`; `AI_ADDRCONFIG` + best-effort `TCP_CONGESTION="bbr"`; smart `TCP_QUICKACK` re-arming + skipping redundant `recv()->EAGAIN`; early parallel `session.start(cfg)` in `main.cpp` before asset/GL init; post-swap RX drain; lowered `ChunkMesherPool` worker priority (`nice +10`, `SCHED_BATCH`).
  - **Net Round 3A (`e9cefe0`) & 3B1 (`09a7e01`)**: Single-IP `TCP_FASTOPEN_CONNECT` (with `EINPROGRESS` TX handling + stale cached DNS eviction on Login failure); stack-allocated `ItemStack::encode_wire_into`; immediate `flush_tx_batch_now()` after `C06` in `kS_PlayerPosLook`; `main_thread` `PR_SET_TIMERSLACK=1` + `nice -5`; `--menu` async `NetClient::prewarm_dns`; `SO_BUSY_POLL=200` + `TCP_NOTSENT_LOWAT=4096`; `200 µs` GPU fence-wait RX slicing (`WorldRenderer::wait_next_frame_slot(on_wait_slice, ctx)`).
- **Reverted During Profiling**:
  - **Probe 3B2 (`7529e03`, reverted `f945504`)**: Pinning `io_thread` (`SCHED_FIFO` prio 10) to the NIC IRQ CPU (CPU 0) contended with `enp1s0` IRQ 130 / `ksoftirqd/0` and degraded VSync `S00` p99 (`159.8 -> 233.9 µs`), `S32` p99 (`141.4 -> 227.2 µs`), and Uncapped `tick_jitter` (`179.4/2502.6 -> 281.1/8509.2 µs`).
- **Measured 3-Round Interleaved Latency (`base_46aa535` -> `net1_dead948` -> `final_f945504`, `CLOCK_MONOTONIC_RAW`, zlib `thr=256`, median `p50 / p99` µs)**:
  - **Uncapped (default PvP mode)**:
    - `S00 -> C00` KeepAlive: `101.8 / 222.3` -> **`97.0 / 184.8 µs`** (`-16.9%` p99)
    - `S32 -> C0F` Standalone: `545.4 / 843.2` -> **`91.9 / 178.1 µs`** (**5.93× faster p50, 4.73× faster p99**)
    - `S32_nc -> C0F` (after `[S29, S2A, S03, S3C]` burst): `551.4 / 818.7` (`net1`: `496.6 / 1567.5`) -> **`93.7 / 274.5 µs`** (**5.88× faster p50 vs base, 5.30× vs net1**)
    - `S32_c -> C0F` (after causal `S15`): `550.9 / 1352.7` -> **`540.3 / 1010.1 µs`** (`-25.3%` p99)
    - `S08 -> C06` PosLook: `458.1` -> **`338.0 µs`** (`-26.2%` p50)
    - `S08+S26 -> C06` (bundled w/ 8 chunk sections): `684.5 / 1157.3` -> **`553.1 / 1112.6 µs`** (`-19.2%` p50)
  - **`--vsync` (`76.94 Hz`)**:
    - `Startup-to-Play`: `85.40 ms` -> **`76.12 ms`** (`-10.9%`)
    - `S00 -> C00` KeepAlive: `67.7` -> **`60.0 µs`** (`-11.4%`)
    - `S32 -> C0F` Standalone: `8969.7 / 9229.4` -> **`56.7 / 152.5 µs`** (**158.2× faster p50!**)
    - `S32_nc -> C0F` (after `[S29, S2A, S03, S3C]` burst): `8975.0 / 9120.4` (`net1`: `8967.2 / 9280.7`) -> **`60.3 / 170.1 µs`** (**148.8× faster p50!**)
    - `tick_jitter p99`: `19460.2` -> **`10884.3 µs`** (`-44.1%`)
- **Final Verification (`f945504`, `568,544` B)**:
  - **CI (`test-asan` + `build-release`)**: All 11 test suites passed (including `encode_small_uncompressed`, `prepare_rx` >128 KiB growth, and `ItemStack::encode_wire_into` parity); `ldd` clean (`BAD_SONAME=0`); `AVX_COUNT=0`.
  - **Mock E2E**: `--auto-combat` PASS (`1525.9 FPS`, `setbacks=0`); `--auto-menu-test` PASS (`2174.4 FPS`, `setbacks=0`); `--auto-walk 1.5` PASS (`1614.6 FPS`, `setbacks=0`).
  - **Live Servers**:
    - `play.pika-network.net:25565`: `state=3`, `rtt=24313us min=22502us`, `entities=28`, `setbacks=0`, **2808.3 FPS avg**, `launch=82.62 ms`, `50.71 MiB` RSS.
    - `play.jartexnetwork.com:25565`: `state=3`, `rtt=29922us min=21700us`, `entities=28`, `setbacks=0`, **1869.7 FPS avg**, `launch=99.12 ms`, `51.87 MiB` RSS.
    - `mc.universocraft.com:25565`: `state=3`, `rtt=172742us min=140301us`, `chunks=49 quads=1451`, **1396.9 FPS avg**, `launch=101.76 ms`, `52.22 MiB` RSS.
    - `--menu` DNS prewarm: cached all 6 `servers.dat` hosts in `~/.cache/slippersteve/dns_cache.txt` (`1373.7 FPS avg`).
  - **M1 8-chunk FPS regression check**: **1113.6 FPS avg** (`p50=0.832 ms`, `cpu=0.132 ms`, `gpu=0.502 ms`, zero FPS regression).

### Lobby NPC & Room-Join Interaction Fix (`dab6334`, CI `50283983660`, 570,544 B)
- **Changes**:
  - **ArmorStand & Hologram Metadata (`src/game/entities.hpp/.cpp`, `src/render/entity_renderer.cpp`)**: Added `Entity::Kind::ARMOR_STAND` for `S0F type=30` and `S0E type=78` (plus `S0E type=51` EnderCrystal and missing mob sizes); parsed `idx=3` (`custom_name_visible`) and `idx=10` ArmorStand flags (`0x01` Small `0.125×0.9875`, `0x10` Marker `0×0`), skipping Marker ArmorStands in both `EntityRenderer` and raycast.
  - **NPC Priority Raycast (`src/game/combat.cpp`)**: Updated `raycast_combat_d` so primary entities (`PLAYER`, `MOB`, visible `ARMOR_STAND`, `EnderCrystal`, `Fireball`) strictly take priority over overlapping invisible non-marker hologram ArmorStands, while standalone invisible non-marker ArmorStands remain clickable.
  - **Clean NPC Right-Click & `S2D` Cleanup (`src/game/session.cpp`)**: Prevented `perform_right_click` from falling through to `C08` after `C02(INTERACT_AT)+C02(INTERACT)` on a `PLAYER` NPC unless holding an active consumable/PvP item (`SWORD_BLOCK`, `BOW`, `FOOD`, `GOLDEN_APPLE`, `DRINK`, `THROWABLE`), added `right_click_delay_ticks = 4`, used creative reach (`5.0/4.5`), masked `gamemode & 0x07u`, and cleared dig/use state on `kS_OpenWindow`.
  - **Lobby NPC & Hologram Nametags (`src/main.cpp`)**: Rendered floating custom nametags for `ARMOR_STAND` holograms and named visible `MOB` NPCs alongside `PLAYER` entities (capped at `48` labels/frame).
- **Verification (`dab6334`)**:
  - **CI (`test-asan` + `build-release`)**: Passed all 11 test suites (including Marker ArmorStand bypass, `S0E type=78` Small ArmorStand, legacy invisible ArmorStand vs Player NPC priority, and EnderCrystal raycast); `BAD_SONAME=0`, `AVX_COUNT=0`.
  - **Mock E2E**: `--auto-combat` PASS (`1539.5 FPS`, `setbacks=0`); `--auto-menu-test` PASS (`2244.6 FPS`, `setbacks=0`); `--auto-walk 1.5` PASS (`1762.6 FPS`, `setbacks=0`).
  - **Live `play.pika-network.net:25565`**: `state=3`, `entities=28`, `setbacks=0`, **2346.9 FPS avg**, `launch=79.65 ms`, `51.61 MiB` RSS.

### Nametags, Team Colors, Dyed Leather & KitPvP Armor/Kit Visuals (`a9bc09d`, CI `50292220766`, 580,944 B)
- **Changes**:
  - **Persistent Player Nametags & Team Color Extraction (`src/game/hud_state.hpp/.cpp`, `src/game/session.cpp`)**: Added `uuid_cache` preserving UUID -> name and display color across `S38 action=4` (`REMOVE_PLAYER`) and `S07 Respawn` (`HudState::on_respawn()`, cleared only on `S01 JoinGame`); parsed the last active `§`-color code in `S3E` team `prefix` (taking precedence over Spigot's default `col=15`/`-1` byte), plus `S38` JSON/legacy display color fallback and `team_prefix_for()`; refreshed `ent.team_rgba` cleanly in `sync_entity_hud_meta()`.
  - **Dyed Leather NBT & Enchant Parsing (`src/game/inventory.hpp/.cpp`, `src/game/entities.hpp/.cpp`)**: Parsed `display.color` `TAG_Int` (`leather_color` `0xAARRGGBB`) and non-empty `ench` lists (`enchanted`) on `ItemStack`; stored `equipment_damage[5]`, `equipment_rgba[5]`, and `equipment_enchant_mask` on `Entity` from `S04 EntityEquipment`.
  - **Per-Slot 3D Armor, Dye, Enchant Glint & Kit Silhouettes (`src/render/entity_renderer.cpp`)**: Rendered distinct boots, leggings, chestplate, helmet, and team waist sash (when wearing non-dyed team armor) with distinct Leather/Chainmail/Iron/Diamond/Gold material colors, dyed leather RGB, 18% enchanted violet tint, and kit weapon silhouettes (sword/axe/bow/rod/potion/gapple/block).
  - **Team-Colored Nametags & 4-Pip Armor Strip (`src/main.cpp`)**: Colored player nametags (`team_prefix + name`, 3px team bar, luminance-lifted readable text, dyed leather fallback) and added a compact `H C L B` 4-pip armor + enchant-glint indicator under armored players' nametags.
- **Verification (`a9bc09d`)**:
  - **CI (`test-asan` + `build-release`)**: Passed all 11 test suites (including `S04` dyed leather + enchant + clear, `S38 ADD+REMOVE` UUID persistence, `S38` JSON color fallback, `S3E` prefix/col precedence, `team_prefix_for()`, and `HudState::on_respawn()` vs `clear()`); `ldd` clean, `AVX_COUNT=0`.
  - **Mock E2E (`tools/mock_server_189.py`)**: `--auto-combat` PASS (`combat_seq=[('C0A',), ('C02', 200, 1)]`, `setbacks=0`, **1100.6 FPS avg**); `--auto-menu-test` PASS (`menu_clicks=[(1, 11, 0, 1, 0, 355)]`, `respawns=2`, `tab=2 sb_lines=2`, `setbacks=0`, **1206.7 FPS avg**); `--auto-walk 1.5` PASS (`pos_moves=34`, `entity_actions=[3, 4]`, `setbacks=0`, **1142.5 FPS avg**).
  - **Live `play.pika-network.net:25565`**: `state=3`, `entities=28`, `setbacks=0`, **3729.7 FPS avg**, `launch=200.67 ms`, `54.46 MiB` RSS.

### Researched Optimization Pass & `--autotool` (`0224ef5`, CI `51797442032`, `607,328` B)
- **Research Scope**: Modrinth API v2 sweep (`1,441` unique optimization mods across popular, newest, legacy `1.7.10`/`1.8.9`/`1.12.2`, and 18 single-word niche queries) + 3 Keenable bulk web sweeps (`48` extracted pages covering `UsefulMods`, `EntityCulling`, `MoreCulling`, `BadOptimizations`, `ImmediatelyFast`, `Iridium`, `Dynamic FPS`, `Bura`, `Better Render Distance`, `PerceptiFrame`, `binary-greedy-meshing`, `Exordium`, `Gnetum`, `Nvidium`, `Modern Sound`, `AudioThrottle`, `Accelerated Recoiling`, `LCull`).
- **Already Implemented (skipped duplicates)**: Sodium/Embeddium/Celeritas-style GL 4.6 Core DSA single-draw 16 B `GpuQuad`, Reversed-Z, BFS section visibility mask, 2-thread L1d greedy mesher, single-atlas HUD ring VBO, disk shader/palette/atlas caches (`DashLoader`), Krypton/FastIPPing/ThreadTweak network stack (`SCHED_FIFO`, zero-`memset` slab framer, stack TX, causal `S32` fast-echo, `TCP_FASTOPEN_CONNECT`, DNS prewarm, `SCHED_BATCH` meshers, `200 µs` fence-wait RX slicing), non-movement block culling, fullbright, cached chunk lookup, stack `SmallBoxList`.
- **Inapplicable / Rejected**: JVM/GC/DFU/shader-pack/Vulkan/mesh-shader (`Nvidium`), lightmap/biome-blend/particle/cloud/block-entity engines (omitted by design), and previously reverted UHD 605 regressions (`OriginUBO`+MDI, `glBlitNamedFramebuffer`, HiZ sky triangle, `kInFlight=4`, CPU 0 `io_thread` pinning).
- **Newly Implemented**:
  - **Bit-Parallel Binary Greedy Mesher & O(1) Visibility** (`src/render/greedy_mesher.cpp`, `src/world/chunk_mesher.cpp`): `uint32_t occ[18][18]` bit-parallel face exposure, `std::countr_zero` skipping without slice `memset`, separate `any_interior_tr` fast-skip for translucent pass, and `compute_section_visibility` using 512 B `op_occ[16][16]` + Menger's Theorem cut shortcuts (`opaque_count < 256 -> 0xFFFFFFFFFULL`, `== 4096 -> 0ULL`).
  - **Camera-Distance Priority Meshing & All-Air Reclamation** (`src/world/chunk_world.hpp/.cpp`): `non_air_count[16]` frees emptied sections and skips allocating all-air incoming sections (`FerriteCore`/`LazyRAM`); `priority_dirty_mask` + `nth_element` camera-distance ordering (`Bura`); `edit_version_` invalidates entity occlusion caches.
  - **Near-First Frustum, Precomputed AABB, O(N) Distance Counting Sort & Spherical Culling** (`src/render/frustum.hpp`, `src/render/world_renderer.hpp/.cpp`): `Near` plane first at index `0`, precomputed `bx/by/bz/ex/ey/ez` in `SectionCullHot`, `float` planes in `FaceBuckets`, 256-bucket logarithmic counting sort for opaque sections, reused `last_frustum()` for entities, and circular horizontal + vertical culling (`--no-spherical-cull`, *Better Render Distance*).
  - **Voxel DDA Entity & Nametag Occlusion Culling + Range Reject** (`src/world/block_palette.hpp/.cpp`, `src/game/entities.hpp`, `src/game/combat.hpp/.cpp`, `src/render/entity_renderer.hpp/.cpp`): 4096-entry `state_occludes` table, 3D Amanatides-Woo integer DDA 6-ray silhouette visibility test (`EntityCulling`/`Iridium`/`SmoothGL`) with `6.0`-block combat safety radius, per-entity voxel+`edit_version` cache, per-kind distance caps (`PLAYER` `max(64, RD*16+8)`, `MOB`/`PROJ` `48`, `ITEM`/`STAND` `32`), nametag culling, and coarse range reject in `raycast_combat_d` (*Accelerated Recoiling*).
  - **Zero-Alloc HUD Caching** (`src/game/inventory.hpp`, `src/game/hud_state.hpp/.cpp`, `src/game/session.hpp/.cpp`, `src/main.cpp`): `sidebar_version`/`tab_version`/`chat_version_`, preformatted `Entity::cached_nametag`, `ItemStack::label_view()`, and stack chat input buffer (`Exordium`/`Gnetum`/`Iridium`).
  - **Wayland Dynamic FPS + `--fps-limit`** (`src/platform/wayland_window.hpp/.cpp`, `src/main.cpp`): tracks `XDG_TOPLEVEL_STATE_ACTIVATED` + `wl_keyboard` focus, throttles unfocused rendering (`--unfocused-fps 15`, `--no-dynamic-fps`) via `wait_events_timeout_ms` while keeping 20 TPS ticks/network live; optional `--fps-limit N`.
  - **True Async Audio Init & Cooldown Dedup** (`src/audio/sound_cues.hpp/.cpp`): moves PCM generation and `dlopen("libpulse-simple.so.0")` fully off the startup thread (*Modern Sound*) + `25 ms` per-cue cooldown (*AudioThrottle*/*Sound Culling*).
  - **`--autotool` (`--auto-tool` / `--no-autotool`, default `false`)** (`src/core/config.hpp`, `src/game/combat.hpp/.cpp`, `src/game/session.hpp/.cpp`): `select_best_hotbar_tool()` scans hotbar `0..8` using `block_break_damage_per_tick()`, preserves held slot on instant-break/unbreakable/ties, prefers non-sword on ties, and emits `C09` before `C0A+C07(0)` in the same atomic tick batch.
- **Hardware Verification (`dwlnext`, Intel N5000 / UHD 605, GPU `717 MHz`)**:
  - **5× Interleaved A/B Median (`chunks8`, `14,764` quads, `base_e3adc32` → `0224ef5`)**: `avg_fps` `1057.9 → 1077.1` (**+1.81%**), `low_1pct_fps` `260.8 → 294.1` (**+12.77%**), `avg_cpu_ms` `0.042 → 0.039 ms` (**-7.14%**), `avg_gpu_ms` `0.510 → 0.510 ms` (**0.00%**), `mesh_ms` `28.76 → 13.15 ms` (**-54.28%**), `launch_ms` `134.58 → 122.52 ms` (**-8.96%**).
  - **3× Interleaved A/B Median (`chunks12`, `20,620` quads)**: `mesh_ms` `33.83 → 23.19 ms` (**-31.45%**), `avg_cpu_ms` `0.048 → 0.046 ms` (**-4.17%**), `launch_ms` `132.43 → 120.56 ms` (**-8.96%**), `avg_fps` `1067.1 → 1027.8` (`-3.68%`, transient jitter `gpu=0.550→0.562`).
  - **3× Interleaved A/B Median (`chunks8 --hud`)**: `avg_fps` `993.3 → 1079.9` (**+8.72%**), `low_1pct_fps` `249.9 → 348.0` (**+39.26%**), `avg_cpu_ms` `0.045 → 0.036 ms` (**-20.00%**), `mesh_ms` `23.02 → 13.61 ms` (**-40.88%**), `launch_ms` `138.79 → 112.89 ms` (**-18.66%**).
  - **Mock E2E (`tools/mock_server_189.py`)**: `--auto-combat` PASS (`1229.9 FPS`, `launch=75.78 ms`, `setbacks=0`), `--auto-menu-test` PASS (`1468.9 FPS`, `launch=73.90 ms`, `setbacks=0`), `--auto-walk 1.5` PASS (`837.8 FPS`, `setbacks=0`), `--autotool --auto-walk 1.5` PASS (`1026.2 FPS`, `setbacks=0`).
  - **Live `play.pika-network.net:25565` (8 s windowed, `entities=28`, `setbacks=0`, `audio=1`)**:
    - `base_e3adc32`: `1569.8 FPS` avg | `180.6` 1% low | `57.4` 0.1% low | `launch=507.54 ms` | `RSS=51.75 MiB`.
    - `0224ef5` (defaults): **`1759.7 FPS` avg (+12.1%)** | **`452.8` 1% low (2.51×)** | **`227.7` 0.1% low (3.97×)** | **`launch=124.39 ms` (4.08× faster)** | **`RSS=50.85 MiB`**.
    - `0224ef5` (`--no-entity-cull --no-spherical-cull`): `1531.6 FPS` avg | `205.4` 1% low | `91.4` 0.1% low | `launch=125.03 ms` | `RSS=50.82 MiB`.
  - **Audit**: `AVX_COUNT=0`, `BAD_SONAME=0`, all 12 unit test suites passing under ASan/UBSan + Release.

### Hardware-Limit Render Latency & Throughput Push (`54b6162`, CI `51803965016`, `610,848` B)
- **Measured Intel UHD 605 (`GLK 3`) Hardware Ceilings (`1024×768` fullscreen, tearing on, `dwlnext`)**:
  - `Empty eglSwapBuffers (XR24 D24)`: **`16,192.2 FPS`** (`0.062 ms`, `gpu=0.000 ms`, `435.6 MHz`) — proves Wayland/EGL swap overhead is NOT what limits rendering.
  - `Clear DEPTH only (XR24 D24)`: **`10,591.1 FPS`** (`0.094 ms`, `gpu=0.000 ms`, `498.9 MHz`).
  - `Clear COLOR|DEPTH only (XR24 D24)`: **`4,101.1 FPS`** (`0.244 ms`, `gpu=0.011 ms`, `490.0 MHz`) — `CCS_E` fast-clear/resolve `RECTLIST`.
  - `1 fullscreen quad (XR24 D24)`: **`2,411.1 FPS`** (`0.415 ms`, `gpu=0.359 ms`, `505.6 MHz`).
  - `1 fullscreen quad NO color clear`: **`2,487.8 FPS`** (`0.402 ms`, `gpu=0.348 ms`, `504.4 MHz`).
  - **Why 10K–20K FPS is physically impossible at `1024×768`**: Intel Gemini Lake UHD 605 (Gen9 LP) fills `1024×768 = 786,432` px in `~0.35 ms` at `500 MHz` (`~2.25 Gpx/s` sustained ROP/CCS fill rate), dropping to `~0.50–0.55 ms` at sustained `200–250 MHz` thermal steady-state — putting the true real-scene hardware wall at **`~1,000–1,120 FPS` sustained (`~1,650–1,700 FPS` cool-turbo)**.
- **Probed & Ruled Out**:
  - Vulkan `ANV` (`VK_PRESENT_MODE_IMMEDIATE_KHR`): `5,885 FPS` empty swap (`0.170 ms`), `1,875 FPS` clear (`0.533 ms`) — slower clear path than GL `iris` `CCS_E`.
  - `RGB565 + D16`: `985.6 FPS` (`norm500=1,997.7`) vs `XR24 + D24` (`norm500=2,384.6`) — disables Gen9 `AUX_CCS_E` compression.
  - `GL_GEQUAL` sky triangle / sky-first horizon draw: `norm250=916.4–1,048.6` vs baseline `glClear(COLOR|DEPTH)` (`1,054.8–1,075.7`).
  - `16 B` HW-VF (`i16x4+u8x4+RGBA8`) and `8 B` compact `uvec2` `GpuQuad`: parity (`norm250=1,036–1,060` vs `1,038–1,052`).
  - `texelFetch` / `glBlitNamedFramebuffer` at `render-scale=0.50`: `norm250=990.3` / `971.0` vs `textureLod` (`1,116.7`).
  - Fence after `eglSwapBuffers`: `norm250=1,014.3–1,051.0` vs fence before swap (`1,054.8–1,075.7`).
- **Implemented (`54b6162`)**:
  - **`--low-latency` & `--max-in-flight N` (`1..3`)** (`src/core/config.hpp`, `src/render/world_renderer.hpp/.cpp`, `src/main.cpp`): Auto queue depth `3` uncapped, `1` under `--vsync` or `--low-latency` (which also disables `mesa_glthread` buffering); safe fence cleanup in `mark_frame_complete()`.
  - **Late-Latching Camera Aim** (`src/main.cpp`): Re-polls Wayland raw pointer deltas immediately before `build_view_proj` so rotation uses the newest input sample before submission.
  - **Time-Budgeted Chunk Streaming** (`src/main.cpp`): Caps live streaming `snap_budget=8` / `drain_step=4` with a `400 µs` budget (keeping `64` / `4 ms` on initial load) so zero completed meshes are dropped and frame pacing stays smooth.
  - **Straddling-Section Per-Bucket Frustum Cull, 64-Bucket Sort & 256-Frame GPU Query Cadence** (`src/render/frustum.hpp`, `src/render/world_renderer.hpp/.cpp`): Added `Frustum::classify_aabb_center_extent()` (`0/1/2`) to run planar slab AABB culling only on buckets of frustum-straddling sections, trimmed counting sort from `256` to `64` buckets, and relaxed `GL_TIME_ELAPSED` polling to every `256` frames.
  - **`EGL_PRESENT_OPAQUE`** (`src/platform/wayland_window.cpp`): Requests `EGL_PRESENT_OPAQUE_EXT=EGL_TRUE` when supported, with clean fallback.
- **3-Round Interleaved Hardware A/B (`base_0224ef5` → `54b6162`, median, `dwlnext`)**:
  - `chunks8`: `norm500` `2425.7 → 2461.7` (**+1.49%**), raw median `1115.8 → 1025.7 FPS` (`230.0 → 208.3 MHz`).
  - `chunks8 --hud`: `norm500` `2378.4 → 2403.7` (**+1.06%**), raw median `1076.7 → 1076.7 FPS` (`p50=0.896 ms`).
  - `chunks12`: `norm500` `2284.3 → 2326.2` (**+1.83%**), raw median `992.6 → 1046.8 FPS` (**+5.46%**), `p50=0.905 ms`.
  - `--low-latency` (`chunks8`): `swap=0.081 ms` (vs `~0.75 ms` at `depth=3`), `gpu=0.482 ms`, `798.9 FPS` (`chunks0 --low-latency`: `swap=0.062 ms`, `1508.1 FPS`).
  - `--max-in-flight=2` (`chunks8`): `1093.6 FPS`, `p50=0.876 ms`, `p99=1.194 ms`, `cpu=0.040 ms`.
  - `--vsync` (`chunks8`, auto `depth=1`): locked **`76.6 FPS`** (`75.4` 1% low, `p50=13.046 ms`).
- **Verification (`54b6162`)**:
  - **CI (`test-asan` + `build-release`)**: Passed all 12 unit test suites (added `classify_aabb_center_extent`, `--low-latency`, and `--max-in-flight` checks); `BAD_SONAME=0`, `AVX_COUNT=0`.
  - **Mock E2E (`tools/mock_server_189.py`)**: `--auto-combat` PASS (`1181.1 FPS`, `cpu=0.086 ms`, `setbacks=0`); `--auto-menu-test` PASS (`1185.2 FPS`, `cpu=0.065 ms`, `setbacks=0`); `--auto-walk 1.5` PASS (`1053.7 FPS`, `cpu=0.093 ms`, `setbacks=0`).
  - **Live `play.pika-network.net:25565`**: `state=3`, `entities=28`, `setbacks=0`, **1740.4 FPS avg**, `launch=113.65 ms`, `51.26 MiB` RSS.

### AutoTool Switch-Back (`d02f137`, CI `51809614141`, `611,520` B)
- **Changes**:
  - **`AutoToolState` (`src/game/combat.hpp`)**: Added lightweight state machine remembering `prev_slot` (`-1` inactive, `0..8` original slot), preserving the original slot across chained multi-block mining (e.g., wool -> stone -> planks), switching back & clearing when sliding onto an instant-break/unbreakable/tied block where the original slot is optimal, and supporting manual override via `reset()`.
  - **`GameSession` Integration (`src/game/session.hpp/.cpp`)**: Split internal `select_hotbar_slot_impl()` from manual `select_hotbar_slot()` (which resets `AutoToolState` before equality check so pressing any hotbar key or scrolling cancels switch-back); reset on `start()`, `S01 JoinGame`, `S07 Respawn`, and `S09 HeldItemSlot`; restored original slot **before** `C0A + C02` on entity attacks (so combat hits and knockback use the original slot), on right-click / held-RMB repeat, on inventory/container open (`E` / `S2D`), on LMB release, on swinging at air, and whenever `!is_digging` while not aiming at a diggable block (keeping the tool during 5-tick `dig_delay_ticks` only while holding LMB on another block to avoid flickering).
  - **Unit Tests (`tests/test_core.cpp`)**: Extended `test_optimizations_and_autotool` covering switch & restore, chained multi-block preservation, sliding onto bedrock/TNT, and manual override.
- **Verification (`d02f137`)**:
  - **CI (`51809614141`)**: `test-asan` + `build-release` passed; `ldd` clean (`BAD_SONAME=0`), `AVX_COUNT=0`.
  - **Mock E2E (`tools/mock_server_189.py`)**: `--auto-combat` PASS (`combat_seq=[('C0A',), ('C02', 200, 1)]`, `setbacks=0`, **1500.4 FPS avg**); `--auto-menu-test` PASS (`menu_clicks=[(1, 11, 0, 1, 0, 355)]`, `setbacks=0`, **2025.3 FPS avg**); `--autotool --auto-walk 1.5` PASS (`pos_moves=35`, `entity_actions=[3, 4]`, `setbacks=0`, **1793.8 FPS avg**).
  - **Live `play.pika-network.net:25565 --autotool --auto-quit 3.0`**: `state=3`, `entities=28`, `setbacks=0`, **2414.7 FPS avg**, `launch=68.30 ms`, `51.20 MiB` RSS.

### Dirty Caches, State Elision, Reflex JIT VSync, `wp_viewporter` & `--output-mode` (`fe9af6a`, CI `51829956266`, `635,192` B)
- **Additional Silicon/API Probes Ruled Out on `dwlnext`**:
  - Zero-copy MDI without `OriginUBO`: `+45–65 µs` CS `MI_LOAD_REGISTER_MEM` overhead vs single draw (`4k mdi_zerocopy` `norm500=2224.9` vs `static_single` `2343.0`; `12k` `1292.1` vs `1340.6`).
  - `glNamedBufferSubData` (`-8%`) and `GL_MAP_FLUSH_EXPLICIT_BIT` (`-11%`) vs persistent coherent `frame_vbo_`.
  - Sky-after-world (`GL_EQUAL`) / `GL_GEQUAL` sky-first (`ren=980–1443 µs` vs `glClear(COLOR|DEPTH)` `ren=485.6 µs`).
  - `wl_output` on `dwlnext`: exposes `1024x768 @ 76.94 Hz`; no `wp_viewporter` on `dwlnext`, while `zwlr_output_manager_v1 v4` is supported.
- **Implemented (`fe9af6a`)**:
  - **Zero-Copy Opaque Visibility Cache & GL State Elision** (`src/render/world_renderer.hpp/.cpp`): Expanded `frame_vbo_` to `4` opaque slots + isolated `3 × 16,384` translucent slots with per-slot `fence_frame_` tracking; caches visible opaque `(world_mesh_gen_, op_key, op_vis, expected_quads)` to skip per-frame CPU->WC `memcpy`; elides redundant `glBindVertexArray`/`glUseProgram` via `world_gl_bound_` + `invalidate_gl_state()`.
  - **Staged/Cached `HudRenderer` (`gl_VertexID`)** (`src/render/hud_renderer.hpp/.cpp`): Removed `corner_vbo_` (`hud_v2` computes corners via `gl_VertexID`), staged quads in L1 RAM, hashed bytes with `memcmp` exact check, and skipped WC uploads across unchanged frames (`4` ring slots).
  - **Precomputed-Rotation Single-Pass `EntityRenderer`** (`src/render/entity_renderer.hpp/.cpp`): Replaced per-instance float `yaw` with `pack_yaw_cs_snorm()` (`entity_v2` `unpackSnorm2x16`, zero VS `cos`/`sin`), L1-staged single `memcpy`, and exported `visible_nametags()` (including marker holograms) to eliminate duplicate map walk and DDA occlusion tests in `main.cpp`.
  - **Cached Hover Raycast, Input-to-Submit Telemetry & Reflex JIT `--vsync` Pacer** (`src/core/bench.hpp`, `src/core/config.hpp`, `src/main.cpp`): Added `avg_lat_ms`/`lat_p50_ms` to `BenchStats`, cached `hover_hit` (re-raycast on `>= 4 ms` / edit / tick / aim change > `0.05°`), and added `--vsync-pace` (default ON) sleeping `period_ns - ewma_work_ns - 1.5 ms` in `<= 2 ms` RX-draining slices based on live `wl_output` refresh rate.
  - **`wp_viewporter` & Opt-In `--output-mode WxH[@Hz]|list`** (`CMakeLists.txt`, `protocols/wlr-output-management-unstable-v1.xml`, `src/platform/wayland_window.hpp/.cpp`, `src/main.cpp`): Automatic `wp_viewporter` scaling when supported; opt-in `zwlr_output_manager_v1 v4` mode switching with unconditional original-mode restore on normal exit, `SIGINT`, and `SIGTERM`.
- **Hardware Verification (`dwlnext`, Intel N5000 / UHD 605, `base_f9bc518` → `fe9af6a`)**:
  - **`chunks8` (5-round interleaved median, `1024×768`)**: `norm500` `2471.0 → 2516.4` (**+1.83%**), raw FPS `942.9 → 956.7`, `avg_cpu_ms` `0.197 → 0.179 ms` (**-9.1%**), `lat_p50=0.159 ms` (steady R5 peak `1011.5 FPS`, `p50=0.965 ms`, `cpu=0.153 ms`, `lat_p50=0.150 ms`).
  - **`chunks8 --hud` (3-round interleaved median, `1024×768`)**: `norm500` `2440.8 → 2468.1` (**+1.12%**), raw FPS `946.8 → 959.5`, `avg_cpu_ms` `0.184 → 0.173 ms` (**-6.0%**), `lat_p50=0.182 ms`.
  - **`chunks12` (3-round interleaved median, `1024×768`)**: `norm500` `2375.4 → 2450.3` (**+3.15%**), raw FPS `912.0 → 920.0`, `avg_cpu_ms` `0.198 → 0.180 ms` (**-9.1%**), `lat_p50=0.168 ms`.
  - **Reflex JIT `--vsync` (`76.94 Hz`)**: `--no-vsync-pace` `76.6 FPS` (`low1=72.3`, `swap=12.825 ms`) → `--vsync-pace` (default) **`76.6 FPS` (`low1=73.2`, `swap=1.986 ms`, 6.46× lower queue wait!)**.
  - **`--low-latency`**: `chunks8` `732.2 FPS` (`swap=0.093 ms`, `lat_p50=0.096 ms`); `chunks0` `1315.9 FPS` (`swap=0.068 ms`, `lat_p50=0.035 ms`).
  - **`--output-mode` Zero-Blit Display-Pipe Scaling** (auto-restored `1024x768 @ 76.940002 Hz` after every run + `SIGTERM`):
    - `chunks8 --output-mode 800x600`: **`1212.5 FPS`** (`p50=0.700 ms`, `norm500=3544.7`, `+40.9%` clk-norm).
    - `chunks8 --output-mode 640x480`: **`1612.4 FPS`** (`p50=0.538 ms`, `norm500=4553.2`, `+80.9%` clk-norm).
    - `chunks0 --output-mode 640x480`: **`2002.0 FPS`** at `128.8 MHz` (`norm500=7773.3`, `gpu=0.028 ms`).
  - **CI, ABI/ISA, Mock E2E & Live Pika**:
    - CI (`51829956266`): all 12 unit test suites passed under ASan/UBSan + Release (added `parse_output_mode`, `--output-mode`/`--vsync-pace`, `pack_yaw_cs_snorm`, `BenchRecorder` latency stats); `BAD_SONAME=0`, `AVX_COUNT=0`.
    - Mock E2E: `--auto-combat` PASS (`792.8 FPS`, `setbacks=0`), `--auto-menu-test` PASS (`1079.2 FPS`, `setbacks=0`), `--autotool --auto-walk 1.5` PASS (`1003.5 FPS`, `setbacks=0`), `--vsync` PASS (`76.6 FPS`, `swap=1.692 ms`, `keepalives=2`, `tx=1`, `setbacks=0`).
    - `SIGTERM` `--output-mode 800x600` test: `rc=0`, `wlr-randr` verified `1024x768 px, 76.940002 Hz (current)`.
    - Live `play.pika-network.net:25565` (5 s A/B): `base_f9bc518` `1262.8 FPS` (`cpu=0.151 ms`, `swap=0.551 ms`, `RSS=50.10 MiB`) → **`fe9af6a` `1446.3 FPS` (+14.5%, `cpu=0.128 ms` -15.2%, `swap=0.477 ms` -13.4%, `lat_p50=0.134 ms`, `RSS=49.22 MiB`, `setbacks=0`)**.

### Sky Reuse, Hidden-Face Quad Merging & 2-Frame Queue (`16aa0ad`, CI `52744086453`, `657,736` B)
- **Corrections to earlier entries**:
  - The "single fullscreen quad = hardware wall" conclusion was wrong for scenes with visible sky. `GL_TIME_ELAPSED` stops before the CCS resolve at swap, so the color clear's real cost was invisible. i915 `fdinfo` (`drm-engine-render`) shows an empty `--chunks 0` frame kept the GPU busy `0.463 ms` while the query reported `0.018 ms`. Use `fdinfo` for GPU cost, not the query.
  - "Sky draw instead of clear" was ruled out earlier because it repainted every sky pixel. Not repainting them is what wins.
  - `dwlnext` uses 0% GPU while the client is fullscreen: direct scanout already works, there is no compositor tax to remove.
  - `norm500` clock normalization is unreliable: part of the frame time does not scale with GPU clock (server scene: `0.65 ms` at `504 MHz`, `0.89 ms` at `212 MHz`). Compare raw FPS on a quiet machine.
- **Implemented**:
  - **Sky reuse** (`src/render/sky_tiles.hpp`, `src/render/world_renderer.cpp`): `EGL_EXT_buffer_age` tells which past frame a back buffer holds. A 64x48 tile mask records what each frame drew (world, translucents, entities, HUD). Only tiles drawn now or in that old frame get sky pixels, drawn at the far plane after opaque geometry. Unknown age, resize or `--render-scale` fall back to a full clear. `--no-sky-reuse` disables it.
  - **Section cover boxes** (`src/render/section_cover.hpp`): up to 8 tight boxes per section, projected as outlines when large on screen, bounding rects below 30 tiles (threshold picked by sweep).
  - **`--verify-sky`**: reads frames back and exits with code 3 if any uncovered pixel is not exactly sky-colored. Run it after touching anything that draws. New draw code must mark `renderer.sky_tiles()`.
  - **Greedy merge across hidden cells** (`src/render/greedy_emit.hpp`, shared by both meshers): quads may run under opaque blocks where the plane is invisible. `chunks 8` `14,764 -> 11,647` quads, `chunks 12` `20,620 -> 16,103`. Tested against an exact per-cell coverage oracle.
  - **2 frames in flight by default** (was 3): same FPS, one less queued frame. The back buffer is acquired before input is sampled.
- **Results (old `fe9af6a` vs new, 4 interleaved runs, median FPS)**:
  - `chunks 8`: `1109 -> 1526` (old runs were disturbed by a background build; its undisturbed level is ~`1175`, so about **+30%**). GPU `0.881 -> 0.647 ms/frame`.
  - `chunks 8 --hud`: `1145 -> 1472` (**+29%**), 1% low `538 -> 634`, p50 `0.827 -> 0.665 ms`.
  - `chunks 12`: `1127 -> 1345` (one new run disturbed; undisturbed ~`1430`, **+27%**).
  - Live `play.pika-network.net` join lobby (mostly sky, 2 runs each): `1902 -> 4295` (**2.26x**), latency p50 `0.115 -> 0.070 ms`, setbacks 0.
  - **No gain** on the mock server view (standing on an island, 73% of the screen is close-up blocks): ~`1100 FPS` both. That view is limited by pixel fill.
  - `--verify-sky`: 0 bad pixels in 4 bench configurations, 4 mock E2E runs and live Pika.
- **Ruled out**: `mesa_glthread` on/off (identical), CPU pinning to 0 or 2 (identical), RGB565 (+3%), D16 (+4%, would z-fight at range), `noccs`/`norbc`/forced SIMD32 (equal or slower), expanded or SSBO-pulled vertices (equal), 16-bit fragment output (Mesa emits the same payload), depth bias for HiZ (no change).
- **Largest remaining lever is power, not code**: i915 requests `750 MHz` constantly but the chip delivers `~210 MHz`. Each busy CPU core lowers it further (`208 -> 140 -> 100 MHz` with 1 and 2 busy cores, temperature flat at `40 C`). `/home/user/,,` pins all cores to 2.7 GHz and the kernel command line has `intel_idle.max_cstate=1`, so idle cores never power down. Lowering the CPU clock while playing is untested because it needs root.

### Refresh-Timed `--vsync` & the Tearing Finding (`6014bca`)
- **Tearing has never worked on this setup.** `tearing=1 (active=1)` only means the hint was sent. A timestamping Wayland proxy shows buffers stay on screen for whole refreshes in every mode. Two independent causes, confirmed in source:
  - i915 rejects async flips of `Y_TILED_CCS` buffers on Gen9/GLK (`skl_plane_can_async_flip`), and Mesa picks that modifier.
  - wlroots `atomic_connector_add()` puts the cursor plane in every commit, even when hidden. i915 rejects async flips that contain any other plane (`intel_async_flip_check_uapi`). `INTEL_DEBUG=noccs` alone therefore does not help (and costs ~20% FPS).
- **Consequence**: `dwlnext` latches the first frame after a refresh and shows it one refresh later. Submit-to-screen was `13.6 ms` uncapped (at any FPS), `14.1 ms` with `--low-latency` and `26.1 ms` with the previous paced `--vsync`, which submitted just after the refresh.
- **Fix** (`src/core/vblank_pacer.hpp`): `--vsync` now submits one frame just before each refresh. Refresh times come from rare probes (a frame callback on an empty commit; frequent probes make the compositor repaint and block the next frame). The period is learned, because the LG W1943 really runs at ~`76.7 Hz` while advertising `76.94`. A late pickup means a missed refresh: the margin grows and one refresh is skipped.
- **Measured submit-to-screen p50 on the real display**: `26.1 -> 2.6 ms` (p90 `3.0`), `--hud` `2.2 ms`, `--chunks 12` `3.4 ms`. Uncapped is unchanged at `13.6 ms`.
- **Ruled out for close-up fill cost**: packed `R32UI`/`R32F` render targets (same speed as RGBA8), overdraw (painted = visible = `73.1%` in the server scene).
- **Open**: real tearing needs a small wlroots patch (leave the cursor plane out of async commits when it is hidden) plus non-CCS buffers in the client. Not applied, it touches the user's compositor.

### Vanilla Ladders, Reach & Shapes, Big Lobbies (`61377cb`)
- **Method**: compared collision, selection, `getMouseOver`, `clickMouse`, `rightClickMouse` and `moveEntity` with decompiled 1.8.9 (reference only).
- **Ladders**: were not solid and counted at head height. Now a `0.125` plate, feet block only. Tests climb, hold with sneak, slide and step off the top, for ladders and vines. Steady climb `0.1176` blocks/tick.
- **Reach**:
  - One missed swing blocked every click for 10 ticks. Vanilla clears that as soon as the button is up at the end of a tick (`sendClickBlockToController(false)`).
  - The crosshair used solid shapes, so buttons, levers, signs, plates, torches, rails, vines and plants could not be targeted. `get_block_selection_boxes()` now has every vanilla shape, tested for all ids and metas.
  - Boats, minecarts, primed TNT, falling blocks and item frames can be targeted and are drawn. Small fireballs cannot (vanilla). Mob sizes corrected. Creative entity reach is `6.0`.
  - Right-clicking any block sends its C08 before the held item is used. Join signs and skull menus need it.
  - The targeted block is outlined.
  - **Vanilla side effects**: tall grass and flowers are hidden by our renderer but block hits as in vanilla (the outline shows them); right-clicking a fence swings instead of sword-blocking.
- **Shapes**: farmland, hopper, wall, pane, corner stairs, cocoa, flower pot, skull, piston head, slime walking, fence/pane attachment rules, and the second step-up attempt.
- **Big lobbies** (`tools/mock_server_189.py --lobby 120`: `94,101` quads, 120 walking players, GPU at `200 MHz`): `510 -> 526 FPS`, CPU per frame `0.71 -> 0.58 ms`, p99 `2.21 -> 2.11 ms`. World pass CPU `241 -> 175 us` without players. Under `--vsync` it holds `76-77 FPS`.
- **Tried and removed**:
  - Same-frame GPU occlusion tests (conditional rendering on section cover boxes). 58% of drawn quads are in fully hidden sections, but skipping them gave erratic FPS (`584-832` vs a steady `615`) and 97% of groups had to be drawn while walking.
  - Meshing each slice in both directions: 1% fewer quads for twice the work.
- Not targetable: paintings (`S10` is not parsed).

### Game-Only FPS Pass (`38b5976`)
- **Entities first** (`begin_world_pass(..., draw_first)`): they occlude the world instead of being painted over it. Also fixes players behind glass missing its tint.
- **One-layer HUD**: hotbar panel and slots premixed (`mix_over`), drop shadows baked into 9x9 glyphs (`push_text_shadowed`).
- **View reuse** (`--no-view-reuse`): visibility, sort, sky marks and draw keys are kept while camera and world are unchanged.
- **Simplified distant colors** (`--simple-terrain N`, default 64, 0 = off): second mesh per section with colors averaged over 4x4 faces. Same silhouette. Changed 0.7% of the pixels in the lobby view.
- **RGB565 framebuffer** (`--no-color16`): earlier it lost to 24-bit because clears were slow without CCS. Sky reuse removed those clears.
- **Results** (medians; GPU ~`200-225 MHz`):
  - Close-up server view: `1089 -> 1223 FPS` (+12%); `1170` without RGB565, `1181` without view reuse.
  - `--chunks 8`: `1469 -> 1632` (+11%), all of it from RGB565. `--hud`: `1411 -> 1582`.
  - 120-player lobby, undisturbed runs: standing ~`524 -> 630`, walking ~`550 -> 650`. Distant colors are 4-9% of that.
  - Pika join lobby: unchanged within noise.
- **`--vsync` pacer fix** (`23578e4`): one of six runs measured `11 ms` submit-to-screen instead of `2.5`. A late probe answer skewed the learned refresh period and the prediction drifted. Reproduced in the compositor model (`1.8 -> 7.6 ms`, or stuck for good) and fixed there; the test now covers delayed probes. CPU bursts did not reproduce it on the real display. Normal runs: `2.4-2.5 ms` in 5 of 5.
- **The close-up "gap" is explained**: the same scene rendered off screen costs `0.77 ms` against `0.80 ms` on screen, so it is the cost of the scene, not of scanout.
- `--verify-sky`: 0 bad pixels in lobby (standing, walking) and all mock E2E runs.

---

## 4. Verification Status

### Tested (M1–M7)
- CI `test-asan` (`clang++ -fsanitize=address,undefined`): `test_packed_quad`, `test_greedy_mesher`, `test_frustum`, `test_config_and_bench`, `test_protocol47_codec_and_framer`, `test_png_and_palette`, `test_chunk_world_mesher_and_pool`, `test_physics_and_collisions`, `test_inventory_and_servers_dat`, `test_entities_and_combat`, `test_hud_state_and_audio`, `test_optimizations_and_autotool` — **all 12 suites passing**.
- CI `build-release`: release test suite pass, `ldd` ABI audit, `objdump -d` zero-AVX verification.
- End-to-end automated & live verification on target PC (`dwlnext`, Intel N5000 / UHD 605): mock Protocol 47 E2E (`--auto-walk`, `--auto-menu-test`, `--auto-combat`), real `servers.dat` (`6` entries), live `play.pika-network.net:25565`, `mc.universocraft.com:25565`, `play.jartexnetwork.com:25565`, and M1–M7 GPU/CPU/RSS benchmarks.

### Untested interactively
- Physical human mouse+keyboard gameplay session (pointer look, inventory drag with cursor, holding `TAB`, chatting live) was tested via unit tests and automated E2E harnesses rather than a live human playtest.
- Optional PGO build was skipped since `-march=goldmont-plus -flto=thin` already keeps CPU submit at `~0.14 ms` (`0.16 ms` with full PvP HUD), well below UHD 605 GPU/scanout time.

---

## 5. Build & Run Quick Reference
- Fetch/download latest release binary built by CI: `python3 tools/ci_fetch.py`
- Launch Server Switcher from `servers.dat`: `./bin/slippersteve --menu`
- Connect directly: `./bin/slippersteve --connect play.pika-network.net:25565`
- **Key flags**: `--user NAME`, `--fov 89`, `--sens 1.0`, `--hit-delay-fix`, `--autotool`, `--item-scroller-ticks N`, `--coords`, `--armor-hud`, `--keystrokes`, `--scoreboard`, `--scoreboard-numbers`, `--no-always-sprint`, `--no-blobbies`, `--no-audio`, `--no-pvp-hud`, `--no-occlusion`, `--no-spherical-cull`, `--no-entity-cull`, `--no-sky-reuse`, `--verify-sky`, `--no-dynamic-fps`, `--unfocused-fps N`, `--fps-limit N`, `--low-latency`, `--max-in-flight N`, `--vsync`, `--no-vsync-pace`, `--output-mode WxH[@Hz]|list`, `--windowed` (both `--flag VAL` and `--flag=VAL` supported).
