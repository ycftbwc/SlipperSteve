# Task

Build a native PvP client from scratch that joins 1.8.x Minecraft servers
(protocol 47) with the highest FPS and lowest input latency my PC can produce.
The project name is the name of the directory containing this TASK.md.

It is not a Java client, mod, launcher or fork. No Java or JVM to build or run
the client. Write the engine ourselves in a native language. Small libraries
for windowing, graphics API, compression and the like are fine.

My servers don't need a Microsoft account, so only build
offline login.

## What matters

1. FPS, stable frame times, input latency and launch time on MY PC.
2. Servers accept me: no kicks, setbacks or anti-cheat flags in normal play.
3. Convenient PvP.

Nothing else matters. This does not need to look like or implement all of
1.8.9. Anything not needed for the three points above gets left out.

## Fidelity

- Must match vanilla 1.8.9 exactly: packets (content, order, timing), the
  20 TPS tick, movement physics, knockback, collision boxes, reach and
  hit detection, inventory actions.
- Free to change or remove: graphics, lighting, models, animations, particles,
  sounds, menus.

You may read decompiled 1.8.9 code as a reference for behavior. Don't commit
it or any Mojang assets to the repo. Load any assets from my local files.

## Before coding

1. Read /home/user/agentcontext/AGENTS.md.
2. Check my CPU, GPU, driver, OpenGL/Vulkan support, RAM and display.
3. Inspect /home/user/archive/Minecraft/yenimc/instances/pvp/ (read-only):
   keybinds, sensitivity, FOV, HUD, PvP and QoL mods, resource packs.
   Keep what helps me fight; list what you're dropping.
4. Research deeply with your Keenable Search skill: protocol 47, vanilla
   physics, anti-cheat behavior, rendering on hardware like mine, and existing
   clients (such as Leafish and Stevenarella). Check claims against primary
   sources.

Then show me a short plan (language, graphics API, architecture, features,
numeric targets, milestones, anything you need from me) and wait for my OK.

## Performance rules

- FPS uncapped and vsync off by default. Rendering is separate from the 20 TPS
  tick, with interpolation and the freshest mouse input each frame.
- Default to the cheapest visuals that keep the game readable for PvP. Every
  visual feature has to justify its frame time.
- Consider greedy meshing, compact vertices, occlusion and frustum culling,
  batched draws, threaded meshing, render scale, and no allocations per frame.
- Tune release builds (LTO, PGO if it helps). Builds run on GitHub's machines,
  so target my CPU explicitly, not "native".
- Build a repeatable benchmark with average FPS, 1% lows, frame times, memory and
  launch time.
- Profile, optimize the biggest cost, measure again. Repeat until gains are
  negligible. Keep only changes the numbers support.

## Rules

- Create a new public GitHub repo.
- Compile the client only with GitHub Actions, never on my machine. Running
  built binaries here is fine. Fix failed builds yourself.
- Don't install packages (pacman or anything similar). If you need something,
  ask me first.
- No cheats or automation that gives an unfair advantage.

## Milestones

Each one must run and be benchmarked before the next:
1. Window, renderer and benchmark.
2. Offline login, stay connected, chat and commands (/login, /register).
3. World loading and rendering.
4. Movement with zero anti-cheat flags.
5. Inventory, hotbar, server menus and server switching.
6. Entities and combat.
7. HUD and QoL.

After each, give me run instructions, what to test and the measured numbers.
Say clearly what is untested. Keep PROGRESS.md updated with decisions, status
and next steps so a new session can continue.
