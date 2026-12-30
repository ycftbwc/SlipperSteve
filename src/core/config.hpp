#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <string>
#include <unistd.h>
#include <vector>

namespace ss {

struct OutputModeSpec {
    bool requested = false;
    bool list_only = false;
    uint32_t width = 0;
    uint32_t height = 0;
    int32_t refresh_mhz = 0;
};

inline bool parse_output_mode(const char* str, OutputModeSpec& out) {
    out = OutputModeSpec{};
    if (!str || str[0] == '\0') return false;
    if (std::strcmp(str, "list") == 0) {
        out.requested = true;
        out.list_only = true;
        return true;
    }
    const char* x_pos = std::strchr(str, 'x');
    if (!x_pos) x_pos = std::strchr(str, 'X');
    if (!x_pos || x_pos == str) return false;

    char* end_w = nullptr;
    const unsigned long w = std::strtoul(str, &end_w, 10);
    if (end_w != x_pos || w < 320ul || w > 4096ul) return false;

    const char* h_start = x_pos + 1;
    if (h_start[0] == '\0' || h_start[0] < '0' || h_start[0] > '9') return false;
    char* end_h = nullptr;
    const unsigned long h = std::strtoul(h_start, &end_h, 10);
    if (h < 240ul || h > 2160ul) return false;

    int32_t ref_mhz = 0;
    if (*end_h == '@') {
        const char* r_start = end_h + 1;
        if (r_start[0] == '\0' || r_start[0] < '0' || r_start[0] > '9') return false;
        char* end_r = nullptr;
        const double hz = std::strtod(r_start, &end_r);
        if (end_r == r_start) return false;
        if (*end_r != '\0' && std::strcmp(end_r, "Hz") != 0 && std::strcmp(end_r, "hz") != 0) {
            return false;
        }
        const long long mhz = std::llround(hz * 1000.0);
        if (mhz < 24000LL || mhz > 1000000LL) return false;
        ref_mhz = static_cast<int32_t>(mhz);
    } else if (*end_h != '\0') {
        return false;
    }

    out.requested = true;
    out.list_only = false;
    out.width = static_cast<uint32_t>(w);
    out.height = static_cast<uint32_t>(h);
    out.refresh_mhz = ref_mhz;
    return true;
}

struct Config {
    // Visual & PvP settings matching user's 1.8.9 PvP profile
    float fov_deg = 89.0f;           // Static FOV (options.txt fov:0.475 -> ~89 deg), dynamic FOV off
    float mouse_sensitivity = 1.0f;  // Vanilla 1.8.9 200% sensitivity
    bool fullscreen = true;
    bool vsync = false;
    bool tearing = true;
    float render_scale = 1.0f;
    uint32_t width = 1024;
    uint32_t height = 768;
    int render_distance = 8;

    // Configurable PvP mechanics (Q2)
    bool hit_delay_fix = false;                 // Default strict vanilla (leftClickCounter=10 on miss)
    bool item_scroller = true;                  // Configurable ItemScroller
    int item_scroller_ticks_per_click = 1;      // Vanilla-safe C0E rate limit (1 click/tick)
    bool auto_tool = false;                     // Auto-switch to fastest hotbar tool when digging (--autotool)

    // PvP clarity defaults
    bool no_hurt_cam = true;
    bool fullbright = true;
    bool blobbies = true;
    bool disable_glthread = false;              // A/B tunable via --no-glthread
    bool enable_audio = true;                  // Q3: hit/block sound cues via --no-audio toggle
    bool show_pvp_hud = true;                  // PvP HUD widgets toggle via --no-pvp-hud
    bool show_armor_hud = false;               // Worn armor HUD/bar disabled by default (--armor-hud to enable)
    bool show_keystrokes = false;              // Disabled by default (--keystrokes to enable)
    bool show_scoreboard = false;              // Disabled by default (--scoreboard or F7 to enable)
    bool scoreboard_numbers = false;           // Disabled by default (--scoreboard-numbers to show)
    bool always_sprint = true;                 // Always Sprint ON by default (F toggles, Ctrl holds)
    bool show_coords = false;                  // XYZ coordinates hidden by default (--coords to enable)

    // Performance, culling & frame pacing
    bool spherical_culling = true;             // Circular horizontal + vertical chunk culling (--no-spherical-cull)
    bool entity_culling = true;                // Voxel DDA entity & nametag occlusion culling (--no-entity-cull)
    bool sky_reuse = true;                     // Keep sky pixels already in the back buffer (--no-sky-reuse)
    bool color16 = true;                       // RGB565 framebuffer: half the color bandwidth (--no-color16)
    int simple_terrain = 64;                   // Sections beyond this many blocks use simplified colors (0 = off)
    bool view_reuse = true;                    // Skip the visibility search while nothing moves (--no-view-reuse)
    bool verify_sky = false;                   // Debug readback check for --sky-reuse (--verify-sky)
    bool dynamic_fps = true;                   // Throttle render rate when window is unfocused (--no-dynamic-fps)
    int unfocused_fps = 15;                    // Target FPS when unfocused (1..60)
    int fps_limit = 0;                         // Optional focused FPS cap (0 = uncapped, 1..1000)
    bool low_latency = false;                  // Minimize GPU queue depth (max_in_flight=1, disable glthread buffering)
    int max_in_flight = 0;                     // 0 = auto (2 uncapped, 1 on --vsync or --low-latency), or explicit 1..3
    bool vsync_pace = true;                    // Submit just before each refresh under --vsync (--no-vsync-pace to disable)
    OutputModeSpec output_mode{};              // Opt-in wlr-output-management mode (--output-mode WxH[@Hz]|list)

    uint32_t effective_max_in_flight() const {
        if (max_in_flight >= 1 && max_in_flight <= 3) return static_cast<uint32_t>(max_in_flight);
        if (low_latency || vsync) return 1u;
        return 2u;
    }

    // Offline identity & connection (Q4: randomized default)
    std::string username;
    std::string connect_host;
    uint16_t connect_port = 25565;
    std::vector<std::string> auto_cmds;
    double auto_quit_seconds = 0.0;

    // Local 1.8.9 assets (read-only runtime loading)
    std::string pack_dir = "/home/user/archive/Minecraft/yenimc/instances/pvp/minecraft/resourcepacks";
    std::string jar_path = "/home/user/archive/Minecraft/yenimc/libraries/com/mojang/minecraft/1.8.9/minecraft-1.8.9-client.jar";
    std::string servers_dat_path = "/home/user/archive/Minecraft/yenimc/instances/pvp/minecraft/servers.dat";
    bool remove_ground_foliage = true;
    bool occlusion_culling = true;
    bool show_hud_in_bench = false;

    // Benchmark & test automation options
    bool benchmark = false;
    bool start_menu = false;
    bool auto_menu_test = false;
    bool auto_combat_test = false;
    double bench_seconds = 5.0;
    double bench_warmup_seconds = 0.5;
    double auto_walk_seconds = 0.0;
    bool json_output = false;
};

// Generates a valid offline Minecraft username (3..16 chars, [A-Za-z0-9_]).
inline std::string generate_random_username() {
    uint32_t rnd = 0;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        ssize_t n = read(fd, &rnd, sizeof(rnd));
        close(fd);
        if (n != static_cast<ssize_t>(sizeof(rnd))) rnd ^= 0x9E3779B9u;
    } else {
        rnd = static_cast<uint32_t>(getpid()) * 2654435761u;
    }
    char buf[24];
    std::snprintf(buf, sizeof(buf), "Slipper_%06x", rnd & 0xFFFFFFu);
    return std::string(buf);
}

// Vanilla 1.8.9 mouse GCD step:
// f = sensitivity * 0.6 + 0.2; gcd = f*f*f * 8.0 * 0.15; delta_deg = raw * gcd
inline double vanilla_mouse_gcd_factor(float sensitivity) {
    const double f = static_cast<double>(sensitivity) * 0.6 + 0.2;
    return f * f * f * 8.0 * 0.15;
}

inline void quantize_vanilla_mouse(double raw_dx, double raw_dy, float sensitivity, double& out_dyaw_deg, double& out_dpitch_deg) {
    const double factor = vanilla_mouse_gcd_factor(sensitivity);
    out_dyaw_deg = raw_dx * factor;
    out_dpitch_deg = raw_dy * factor;
}

// Exact Minecraft 1.8.9 EntityRenderer + Entity.setAngles float/double GCD arithmetic.
inline void apply_vanilla_mouse_delta(double step_dx, double step_dy, float sensitivity, float& yaw, float& pitch) {
    const float f = sensitivity * 0.6f + 0.2f;
    const float f1 = f * f * f * 8.0f;
    const float f2 = static_cast<float>(step_dx) * f1;
    const float f3 = static_cast<float>(step_dy) * f1;
    yaw = static_cast<float>(static_cast<double>(yaw) + static_cast<double>(f2) * 0.15);
    pitch = std::clamp(
        static_cast<float>(static_cast<double>(pitch) + static_cast<double>(f3) * 0.15),
        -90.0f, 90.0f);
}

inline bool is_valid_username(const std::string& name) {
    if (name.size() < 3 || name.size() > 16) return false;
    for (unsigned char c : name) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok) return false;
    }
    return true;
}

enum class CliParseStatus {
    Ok,
    Help,
    Error,
};

inline CliParseStatus parse_cli(int argc, char** argv, Config& cfg) {
    if (cfg.username.empty()) {
        cfg.username = generate_random_username();
    }

    struct BoolFlag {
        const char* name;
        bool Config::* member;
        bool value;
    };
    static constexpr BoolFlag kBoolFlags[] = {
        {"--menu", &Config::start_menu, true},
        {"--no-menu", &Config::start_menu, false},
        {"--armor-hud", &Config::show_armor_hud, true},
        {"--no-armor-hud", &Config::show_armor_hud, false},
        {"--keystrokes", &Config::show_keystrokes, true},
        {"--no-keystrokes", &Config::show_keystrokes, false},
        {"--scoreboard", &Config::show_scoreboard, true},
        {"--no-scoreboard", &Config::show_scoreboard, false},
        {"--scoreboard-numbers", &Config::scoreboard_numbers, true},
        {"--no-scoreboard-numbers", &Config::scoreboard_numbers, false},
        {"--always-sprint", &Config::always_sprint, true},
        {"--toggle-sprint", &Config::always_sprint, true},
        {"--no-always-sprint", &Config::always_sprint, false},
        {"--no-toggle-sprint", &Config::always_sprint, false},
        {"--coords", &Config::show_coords, true},
        {"--no-coords", &Config::show_coords, false},
        {"--vsync", &Config::vsync, true},
        {"--no-vsync", &Config::vsync, false},
        {"--fullscreen", &Config::fullscreen, true},
        {"--no-fullscreen", &Config::fullscreen, false},
        {"--windowed", &Config::fullscreen, false},
        {"--tearing", &Config::tearing, true},
        {"--no-tearing", &Config::tearing, false},
        {"--glthread", &Config::disable_glthread, false},
        {"--no-glthread", &Config::disable_glthread, true},
        {"--hit-delay-fix", &Config::hit_delay_fix, true},
        {"--no-hit-delay-fix", &Config::hit_delay_fix, false},
        {"--item-scroller", &Config::item_scroller, true},
        {"--no-item-scroller", &Config::item_scroller, false},
        {"--autotool", &Config::auto_tool, true},
        {"--auto-tool", &Config::auto_tool, true},
        {"--no-autotool", &Config::auto_tool, false},
        {"--no-auto-tool", &Config::auto_tool, false},
        {"--spherical-cull", &Config::spherical_culling, true},
        {"--no-spherical-cull", &Config::spherical_culling, false},
        {"--entity-cull", &Config::entity_culling, true},
        {"--no-entity-cull", &Config::entity_culling, false},
        {"--sky-reuse", &Config::sky_reuse, true},
        {"--no-sky-reuse", &Config::sky_reuse, false},
        {"--verify-sky", &Config::verify_sky, true},
        {"--color16", &Config::color16, true},
        {"--no-color16", &Config::color16, false},
        {"--view-reuse", &Config::view_reuse, true},
        {"--no-view-reuse", &Config::view_reuse, false},
        {"--dynamic-fps", &Config::dynamic_fps, true},
        {"--no-dynamic-fps", &Config::dynamic_fps, false},
        {"--low-latency", &Config::low_latency, true},
        {"--no-low-latency", &Config::low_latency, false},
        {"--vsync-pace", &Config::vsync_pace, true},
        {"--no-vsync-pace", &Config::vsync_pace, false},
        {"--blobbies", &Config::blobbies, true},
        {"--no-blobbies", &Config::blobbies, false},
        {"--audio", &Config::enable_audio, true},
        {"--no-audio", &Config::enable_audio, false},
        {"--pvp-hud", &Config::show_pvp_hud, true},
        {"--no-pvp-hud", &Config::show_pvp_hud, false},
        {"--no-hud", &Config::show_pvp_hud, false},
        {"--occlusion", &Config::occlusion_culling, true},
        {"--no-occlusion", &Config::occlusion_culling, false},
        {"--benchmark", &Config::benchmark, true},
        {"--auto-menu-test", &Config::auto_menu_test, true},
        {"--auto-combat", &Config::auto_combat_test, true},
        {"--hud", &Config::show_hud_in_bench, true},
        {"--json", &Config::json_output, true},
    };

    bool port_overridden = false;
    for (int i = 1; i < argc; ++i) {
        const char* raw_a = argv[i];
        const char* eq = (std::strncmp(raw_a, "--", 2) == 0) ? std::strchr(raw_a, '=') : nullptr;
        const std::string key = eq
            ? std::string(raw_a, static_cast<size_t>(eq - raw_a))
            : std::string(raw_a);
        const char* eq_val = eq ? (eq + 1) : nullptr;

        auto need_val = [&](const char* flag_name, bool allow_leading_dash = false) -> const char* {
            if (eq_val != nullptr) {
                if (eq_val[0] == '\0') {
                    std::fprintf(stderr, "Missing value for %s\n", flag_name);
                    return nullptr;
                }
                return eq_val;
            }
            if (i + 1 >= argc) {
                std::fprintf(stderr, "Missing value for %s\n", flag_name);
                return nullptr;
            }
            const char* v = argv[i + 1];
            if (!allow_leading_dash && v[0] == '-') {
                std::fprintf(stderr, "Missing value for %s (got flag '%s')\n", flag_name, v);
                return nullptr;
            }
            ++i;
            return v;
        };
        auto reject_eq = [&]() -> bool {
            if (eq_val != nullptr) {
                std::fprintf(stderr, "Flag '%s' does not take a value ('%s')\n", key.c_str(), eq_val);
                return true;
            }
            return false;
        };

        if (key == "--help" || key == "-h") {
            if (reject_eq()) return CliParseStatus::Error;
            std::printf(
                "SlipperSteve (1.8.9 Native PvP Client)\n"
                "Usage: slippersteve [options] (both --flag VAL and --flag=VAL supported)\n"
                "  --connect HOST[:PORT]   Connect to a 1.8.9 server (--server, -c, connect)\n"
                "  --port PORT             Override server port 1..65535 (-p)\n"
                "  --menu / --no-menu      Open servers.dat switcher overlay on startup\n"
                "  --user NAME             Set offline username (--username, -u; default random)\n"
                "  --windowed/--fullscreen Window mode (default fullscreen)\n"
                "  --width W --height H    Window/framebuffer dimensions (default 1024x768)\n"
                "  --render-scale F        Internal render scale 0.25..1.0 (default 1.0)\n"
                "  --chunks N              Chunk radius 0..16 (--render-distance, default 8)\n"
                "  --fov DEG               Static FOV in degrees (default 89.0)\n"
                "  --sens F                Mouse sensitivity 0.0..2.0 (--sensitivity, default 1.0)\n"
                "  --vsync / --no-vsync    One frame per refresh, submitted just before it: lowest latency without tearing\n"
                "  --tearing / --no-tearing Wayland async tearing hint (default on)\n"
                "  --glthread / --no-glthread Toggle mesa_glthread before EGL init\n"
                "  --hit-delay-fix         Enable 1.7-style hit delay fix (default off)\n"
                "  --item-scroller-ticks N ItemScroller C0E ticks/click (default 1)\n"
                "  --no-item-scroller      Disable Shift+Drag ItemScroller\n"
                "  --autotool              Auto-switch to fastest hotbar tool when digging (default off)\n"
                "  --no-autotool           Disable AutoTool (--auto-tool / --no-auto-tool)\n"
                "  --armor-hud             Show worn armor icons/bar (default off)\n"
                "  --keystrokes            Show WASD/LMB/RMB/SPACE keystrokes HUD (default off)\n"
                "  --scoreboard            Show compact scoreboard sidebar (default off, F7)\n"
                "  --scoreboard-numbers    Show numeric scores on scoreboard sidebar\n"
                "  --always-sprint         Start with ToggleSprint ON (default; --toggle-sprint, F)\n"
                "  --no-always-sprint      Start with ToggleSprint OFF (--no-toggle-sprint)\n"
                "  --coords / --no-coords  Show XYZ coordinates on HUD (default off)\n"
                "  --no-pvp-hud / --no-hud Disable HUD info/CPS bars\n"
                "  --no-blobbies           Disable Blobbies smooth silhouette styling\n"
                "  --no-audio              Disable hit/crit/hurt/block audio cues\n"
                "  --servers-dat PATH      Path to servers.dat NBT file\n"
                "  --pack-dir PATH         Directory with local resource packs\n"
                "  --jar-path PATH         Path to local 1.8.9 client jar\n"
                "  --no-occlusion          Disable section BFS occlusion culling\n"
                "  --no-sky-reuse          Repaint the whole sky every frame (default: only where it changed)\n"
                "  --color16 / --no-color16 16-bit colors, a little faster (default on)\n"
                "  --simple-terrain N      Simplify block colors beyond N blocks (default 64, 0 = off)\n"
                "  --no-view-reuse         Search for visible sections even when nothing moved\n"
                "  --verify-sky            Debug: read frames back and fail on stale sky pixels\n"
                "  --no-spherical-cull     Disable circular horizontal/vertical chunk culling\n"
                "  --no-entity-cull        Disable voxel DDA entity/nametag occlusion culling\n"
                "  --no-dynamic-fps        Disable unfocused window FPS throttling\n"
                "  --unfocused-fps N       Unfocused target FPS 1..60 (default 15)\n"
                "  --fps-limit N           Optional focused FPS cap 0..1000 (default 0 = uncapped)\n"
                "  --low-latency           Minimize GPU queue depth (max-in-flight=1, no-glthread)\n"
                "  --max-in-flight N       Explicit GPU frames-in-flight 1..3 (default auto)\n"
                "  --no-vsync-pace         Plain EGL vsync instead of refresh-timed submission\n"
                "  --output-mode WxH[@Hz]|list Switch display mode for run and restore on exit\n"
                "  --cmd STRING            Send chat/command after joining (repeatable)\n"
                "  --auto-quit N           Exit cleanly after N seconds\n"
                "  --auto-walk N           Automated walk/sprint/jump test for N sec\n"
                "  --auto-menu-test        Automated Compass->S2D->Click menu switch test\n"
                "  --auto-combat           Automated aim->C0A->C02->S1A combat test\n"
                "  --benchmark             Run deterministic PvP arena benchmark\n"
                "  --seconds N / --warmup N Benchmark duration/warmup (default 5.0 / 0.5)\n"
                "  --hud / --json          Draw HUD in --benchmark / print JSON summary\n");
            return CliParseStatus::Help;
        }

        bool matched_bool = false;
        for (const BoolFlag& bf : kBoolFlags) {
            if (key == bf.name) {
                if (reject_eq()) return CliParseStatus::Error;
                cfg.*(bf.member) = bf.value;
                matched_bool = true;
                break;
            }
        }
        if (matched_bool) continue;

        if (key == "--seconds") {
            const char* v = need_val(key.c_str());
            if (!v) return CliParseStatus::Error;
            cfg.bench_seconds = std::max(0.2, std::strtod(v, nullptr));
        } else if (key == "--warmup") {
            const char* v = need_val(key.c_str());
            if (!v) return CliParseStatus::Error;
            cfg.bench_warmup_seconds = std::max(0.0, std::strtod(v, nullptr));
        } else if (key == "--chunks" || key == "--render-distance") {
            const char* v = need_val(key.c_str());
            if (!v) return CliParseStatus::Error;
            cfg.render_distance = std::clamp(static_cast<int>(std::strtol(v, nullptr, 10)), 0, 16);
        } else if (key == "--render-scale") {
            const char* v = need_val(key.c_str());
            if (!v) return CliParseStatus::Error;
            cfg.render_scale = std::clamp(static_cast<float>(std::strtod(v, nullptr)), 0.25f, 1.0f);
        } else if (key == "--width") {
            const char* v = need_val(key.c_str());
            if (!v) return CliParseStatus::Error;
            cfg.width = std::max(320u, static_cast<uint32_t>(std::strtoul(v, nullptr, 10)));
        } else if (key == "--height") {
            const char* v = need_val(key.c_str());
            if (!v) return CliParseStatus::Error;
            cfg.height = std::max(240u, static_cast<uint32_t>(std::strtoul(v, nullptr, 10)));
        } else if (key == "--user" || key == "--username" || key == "-u") {
            const char* v = need_val(key.c_str());
            if (!v) return CliParseStatus::Error;
            if (!is_valid_username(v)) {
                std::fprintf(stderr, "Invalid username '%s' (must be 3..16 chars [A-Za-z0-9_])\n", v);
                return CliParseStatus::Error;
            }
            cfg.username = v;
        } else if (key == "--fov") {
            const char* v = need_val(key.c_str());
            if (!v) return CliParseStatus::Error;
            cfg.fov_deg = std::clamp(static_cast<float>(std::strtod(v, nullptr)), 30.0f, 130.0f);
        } else if (key == "--sens" || key == "--sensitivity") {
            const char* v = need_val(key.c_str());
            if (!v) return CliParseStatus::Error;
            cfg.mouse_sensitivity = std::clamp(static_cast<float>(std::strtod(v, nullptr)), 0.0f, 2.0f);
        } else if (key == "--item-scroller-ticks") {
            const char* v = need_val(key.c_str());
            if (!v) return CliParseStatus::Error;
            cfg.item_scroller_ticks_per_click = std::clamp(static_cast<int>(std::strtol(v, nullptr, 10)), 1, 20);
        } else if (key == "--unfocused-fps") {
            const char* v = need_val(key.c_str());
            if (!v) return CliParseStatus::Error;
            cfg.unfocused_fps = std::clamp(static_cast<int>(std::strtol(v, nullptr, 10)), 1, 60);
        } else if (key == "--simple-terrain") {
            const char* v = need_val(key.c_str());
            if (!v) return CliParseStatus::Error;
            cfg.simple_terrain = std::clamp(static_cast<int>(std::strtol(v, nullptr, 10)), 0, 1000);
        } else if (key == "--fps-limit") {
            const char* v = need_val(key.c_str());
            if (!v) return CliParseStatus::Error;
            cfg.fps_limit = std::clamp(static_cast<int>(std::strtol(v, nullptr, 10)), 0, 1000);
        } else if (key == "--max-in-flight") {
            const char* v = need_val(key.c_str());
            if (!v) return CliParseStatus::Error;
            char* end = nullptr;
            const long q = std::strtol(v, &end, 10);
            if (end == v || *end != '\0' || q < 1 || q > 3) {
                std::fprintf(stderr, "Invalid --max-in-flight '%s' (must be 1..3)\n", v);
                return CliParseStatus::Error;
            }
            cfg.max_in_flight = static_cast<int>(q);
        } else if (key == "--output-mode") {
            const char* v = need_val(key.c_str());
            if (!v) return CliParseStatus::Error;
            if (!parse_output_mode(v, cfg.output_mode)) {
                std::fprintf(stderr, "Invalid --output-mode '%s' (expected WxH[@Hz] or list)\n", v);
                return CliParseStatus::Error;
            }
        } else if (key == "--servers-dat") {
            const char* v = need_val(key.c_str(), true);
            if (!v) return CliParseStatus::Error;
            cfg.servers_dat_path = v;
        } else if (key == "--connect" || key == "--server" || key == "-c" || key == "connect") {
            const char* v = need_val(key.c_str(), false);
            if (!v) return CliParseStatus::Error;
            std::string s(v);
            size_t colon = s.rfind(':');
            if (colon != std::string::npos && s.find(']') == std::string::npos) {
                cfg.connect_host = s.substr(0, colon);
                const unsigned long p = std::strtoul(s.substr(colon + 1).c_str(), nullptr, 10);
                if (p >= 1 && p <= 65535) {
                    cfg.connect_port = static_cast<uint16_t>(p);
                    port_overridden = true;
                } else if (!port_overridden) {
                    cfg.connect_port = 25565;
                }
            } else {
                cfg.connect_host = s;
                if (!port_overridden) cfg.connect_port = 25565;
            }
        } else if (key == "--port" || key == "-p") {
            const char* v = need_val(key.c_str(), false);
            if (!v) return CliParseStatus::Error;
            char* end = nullptr;
            const unsigned long p = std::strtoul(v, &end, 10);
            if (end == v || *end != '\0' || p < 1 || p > 65535) {
                std::fprintf(stderr, "Invalid port '%s' (must be 1..65535)\n", v);
                return CliParseStatus::Error;
            }
            cfg.connect_port = static_cast<uint16_t>(p);
            port_overridden = true;
        } else if (key == "--cmd") {
            const char* v = need_val(key.c_str(), true);
            if (!v) return CliParseStatus::Error;
            cfg.auto_cmds.emplace_back(v);
        } else if (key == "--auto-quit") {
            const char* v = need_val(key.c_str());
            if (!v) return CliParseStatus::Error;
            cfg.auto_quit_seconds = std::max(0.1, std::strtod(v, nullptr));
        } else if (key == "--auto-walk") {
            const char* v = need_val(key.c_str());
            if (!v) return CliParseStatus::Error;
            cfg.auto_walk_seconds = std::max(0.1, std::strtod(v, nullptr));
        } else if (key == "--pack-dir") {
            const char* v = need_val(key.c_str(), true);
            if (!v) return CliParseStatus::Error;
            cfg.pack_dir = v;
        } else if (key == "--jar-path") {
            const char* v = need_val(key.c_str(), true);
            if (!v) return CliParseStatus::Error;
            cfg.jar_path = v;
        } else {
            std::fprintf(stderr, "Unknown argument: %s (run with --help for options)\n", raw_a);
            return CliParseStatus::Error;
        }
    }
    if (cfg.low_latency) {
        cfg.disable_glthread = true;
    }
    return CliParseStatus::Ok;
}

}  // namespace ss
