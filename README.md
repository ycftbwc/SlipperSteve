# SlipperSteve

Native C++20 high-FPS, low-latency Minecraft 1.8.9 (protocol 47) PvP client built from scratch for Linux/Wayland (`Intel N5000 / UHD 605` target).

See [PROGRESS.md](PROGRESS.md) for current milestone status, benchmark measurements, architecture decisions, and next steps.

## Quick Start (Prebuilt via GitHub Actions)

```bash
# Interactive PvP arena preview (click to lock mouse, WASD/Space/Shift move, Ctrl sprint, Esc unlock/quit)
./bin/slippersteve

# Repeatable 8-chunk PvP arena benchmark (fullscreen, tearing on, VSync off)
./bin/slippersteve --benchmark

# Bare swapchain ceiling / 12-chunk stress
./bin/slippersteve --benchmark --chunks 0 --seconds 4
./bin/slippersteve --benchmark --chunks 12 --seconds 5
```

## Fetch Latest CI Build

```bash
python3 tools/ci_fetch.py
```
