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

    // PvP clarity defaults
    bool no_hurt_cam = true;
    bool fullbright = true;
    bool blobbies = true;
    bool disable_glthread = false;              // A/B tunable via --no-glthread
    bool enable_audio = true;                  // Q3: hit/block sound cues via --no-audio toggle
    bool show_pvp_hud = true;                  // PvP HUD widgets toggle via --no-pvp-hud
    bool show_keystrokes = false;              // Disabled by default (--keystrokes to enable)
    bool show_scoreboard = false;              // Disabled by default (--scoreboard or F7 to enable)
    bool scoreboard_numbers = false;           // Disabled by default (--scoreboard-numbers to show)
    bool always_sprint = true;                 // Always Sprint ON by default (F toggles, Ctrl holds)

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

inline bool is_valid_username(const std::string& name) {
    if (name.size() < 3 || name.size() > 16) return false;
    for (unsigned char c : name) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok) return false;
    }
    return true;
}

inline bool parse_cli(int argc, char** argv, Config& cfg) {
    if (cfg.username.empty()) {
        cfg.username = generate_random_username();
    }
    for (int i = 1; i < argc; ++i) {
        const char* a = argv[i];
        auto need_val = [&](const char* flag) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "Missing value for %s\n", flag);
                return nullptr;
            }
            return argv[++i];
        };
        if (std::strcmp(a, "--help") == 0 || std::strcmp(a, "-h") == 0) {
            std::printf(
                "SlipperSteve (Milestone 1)\n"
                "Usage: slippersteve [options]\n"
                "  --benchmark           Run deterministic PvP arena benchmark\n"
                "  --seconds N           Benchmark duration in seconds (default 5.0)\n"
                "  --warmup N            Benchmark warmup seconds (default 0.5)\n"
                "  --chunks N            Chunk radius (0=empty bare benchmark, default 8)\n"
                "  --render-scale F      Internal render scale 0.25..1.0 (default 1.0)\n"
                "  --windowed            Start windowed instead of fullscreen\n"
                "  --fullscreen          Start fullscreen (default)\n"
                "  --width W --height H  Window/framebuffer dimensions (default 1024x768)\n"
                "  --vsync               Enable VSync (swap interval 1)\n"
                "  --tearing             Enable Wayland async tearing hint (default)\n"
                "  --no-tearing          Disable Wayland async tearing hint\n"
                "  --no-glthread         Force mesa_glthread=false before EGL init\n"
                "  --user NAME           Set offline username (default random Slipper_xxxxxx)\n"
                "  --fov DEG             Set static FOV in degrees (default 89.0)\n"
                "  --sens F              Set mouse sensitivity 0.0..1.0 (default 1.0)\n"
                "  --hit-delay-fix         Enable 1.7-style hit delay fix (default off)\n"
                "  --item-scroller-ticks N ItemScroller C0E ticks/click (default 1)\n"
                "  --no-item-scroller      Disable Shift+Drag ItemScroller\n"
                "  --connect HOST[:PORT]   Connect to a 1.8.9 server (offline login)\n"
                "  --menu                  Open servers.dat switcher overlay on startup\n"
                "  --servers-dat PATH      Path to servers.dat NBT file\n"
                "  --cmd STRING            Send chat/command after joining (repeatable)\n"
                "  --auto-quit N           Exit cleanly after N seconds\n"
                "  --auto-walk N         Run automated walk/sprint/jump/sneak test for N sec\n"
                "  --auto-menu-test        Run automated Compass->S2D->Click menu switch test\n"
                "  --auto-combat           Run automated aim->C0A->C02->S1A combat test\n"
                "  --no-blobbies           Disable Blobbies smooth silhouette styling\n"
                "  --no-audio              Disable hit/crit/hurt/block audio cues\n"
                "  --no-pvp-hud            Disable HUD info/armor/CPS bars\n"
                "  --keystrokes            Show WASD/LMB/RMB/SPACE keystrokes HUD\n"
                "  --scoreboard            Show right-side scoreboard sidebar (default off, F7)\n"
                "  --scoreboard-numbers    Show numeric scores on scoreboard sidebar\n"
                "  --always-sprint         Start with ToggleSprint ON (default)\n"
                "  --no-always-sprint      Start with ToggleSprint OFF (press F to toggle)\n"
                "  --pack-dir PATH         Directory with local resource packs\n"
                "  --jar-path PATH       Path to local 1.8.9 client jar\n"
                "  --no-occlusion        Disable section BFS occlusion culling\n"
                "  --hud                 Draw HUD during --benchmark\n"
                "  --json                Print JSON benchmark line\n");
            return false;
        } else if (std::strcmp(a, "--benchmark") == 0) {
            cfg.benchmark = true;
        } else if (std::strcmp(a, "--seconds") == 0) {
            const char* v = need_val(a);
            if (!v) return false;
            cfg.bench_seconds = std::max(0.2, std::strtod(v, nullptr));
        } else if (std::strcmp(a, "--warmup") == 0) {
            const char* v = need_val(a);
            if (!v) return false;
            cfg.bench_warmup_seconds = std::max(0.0, std::strtod(v, nullptr));
        } else if (std::strcmp(a, "--chunks") == 0) {
            const char* v = need_val(a);
            if (!v) return false;
            cfg.render_distance = std::clamp(static_cast<int>(std::strtol(v, nullptr, 10)), 0, 16);
        } else if (std::strcmp(a, "--render-scale") == 0) {
            const char* v = need_val(a);
            if (!v) return false;
            cfg.render_scale = std::clamp(static_cast<float>(std::strtod(v, nullptr)), 0.25f, 1.0f);
        } else if (std::strcmp(a, "--windowed") == 0) {
            cfg.fullscreen = false;
        } else if (std::strcmp(a, "--fullscreen") == 0) {
            cfg.fullscreen = true;
        } else if (std::strcmp(a, "--width") == 0) {
            const char* v = need_val(a);
            if (!v) return false;
            cfg.width = std::max(320u, static_cast<uint32_t>(std::strtoul(v, nullptr, 10)));
        } else if (std::strcmp(a, "--height") == 0) {
            const char* v = need_val(a);
            if (!v) return false;
            cfg.height = std::max(240u, static_cast<uint32_t>(std::strtoul(v, nullptr, 10)));
        } else if (std::strcmp(a, "--vsync") == 0) {
            cfg.vsync = true;
        } else if (std::strcmp(a, "--tearing") == 0) {
            cfg.tearing = true;
        } else if (std::strcmp(a, "--no-tearing") == 0) {
            cfg.tearing = false;
        } else if (std::strcmp(a, "--no-glthread") == 0) {
            cfg.disable_glthread = true;
        } else if (std::strcmp(a, "--user") == 0) {
            const char* v = need_val(a);
            if (!v) return false;
            if (!is_valid_username(v)) {
                std::fprintf(stderr, "Invalid username '%s' (must be 3..16 chars [A-Za-z0-9_])\n", v);
                return false;
            }
            cfg.username = v;
        } else if (std::strcmp(a, "--fov") == 0) {
            const char* v = need_val(a);
            if (!v) return false;
            cfg.fov_deg = std::clamp(static_cast<float>(std::strtod(v, nullptr)), 30.0f, 130.0f);
        } else if (std::strcmp(a, "--sens") == 0) {
            const char* v = need_val(a);
            if (!v) return false;
            cfg.mouse_sensitivity = std::clamp(static_cast<float>(std::strtod(v, nullptr)), 0.0f, 2.0f);
        } else if (std::strcmp(a, "--hit-delay-fix") == 0) {
            cfg.hit_delay_fix = true;
        } else if (std::strcmp(a, "--item-scroller-ticks") == 0) {
            const char* v = need_val(a);
            if (!v) return false;
            cfg.item_scroller_ticks_per_click = std::clamp(static_cast<int>(std::strtol(v, nullptr, 10)), 1, 20);
        } else if (std::strcmp(a, "--no-item-scroller") == 0) {
            cfg.item_scroller = false;
        } else if (std::strcmp(a, "--menu") == 0) {
            cfg.start_menu = true;
        } else if (std::strcmp(a, "--auto-menu-test") == 0) {
            cfg.auto_menu_test = true;
        } else if (std::strcmp(a, "--auto-combat") == 0) {
            cfg.auto_combat_test = true;
        } else if (std::strcmp(a, "--no-blobbies") == 0) {
            cfg.blobbies = false;
        } else if (std::strcmp(a, "--no-audio") == 0) {
            cfg.enable_audio = false;
        } else if (std::strcmp(a, "--no-pvp-hud") == 0) {
            cfg.show_pvp_hud = false;
        } else if (std::strcmp(a, "--keystrokes") == 0) {
            cfg.show_keystrokes = true;
        } else if (std::strcmp(a, "--scoreboard") == 0) {
            cfg.show_scoreboard = true;
        } else if (std::strcmp(a, "--scoreboard-numbers") == 0) {
            cfg.scoreboard_numbers = true;
        } else if (std::strcmp(a, "--always-sprint") == 0) {
            cfg.always_sprint = true;
        } else if (std::strcmp(a, "--no-always-sprint") == 0) {
            cfg.always_sprint = false;
        } else if (std::strcmp(a, "--servers-dat") == 0) {
            const char* v = need_val(a);
            if (!v) return false;
            cfg.servers_dat_path = v;
        } else if (std::strcmp(a, "--connect") == 0) {
            const char* v = need_val(a);
            if (!v) return false;
            std::string s(v);
            size_t colon = s.rfind(':');
            if (colon != std::string::npos && s.find(']') == std::string::npos) {
                cfg.connect_host = s.substr(0, colon);
                cfg.connect_port = static_cast<uint16_t>(std::strtoul(s.substr(colon + 1).c_str(), nullptr, 10));
                if (cfg.connect_port == 0) cfg.connect_port = 25565;
            } else {
                cfg.connect_host = s;
                cfg.connect_port = 25565;
            }
        } else if (std::strcmp(a, "--cmd") == 0) {
            const char* v = need_val(a);
            if (!v) return false;
            cfg.auto_cmds.emplace_back(v);
        } else if (std::strcmp(a, "--auto-quit") == 0) {
            const char* v = need_val(a);
            if (!v) return false;
            cfg.auto_quit_seconds = std::max(0.1, std::strtod(v, nullptr));
        } else if (std::strcmp(a, "--auto-walk") == 0) {
            const char* v = need_val(a);
            if (!v) return false;
            cfg.auto_walk_seconds = std::max(0.1, std::strtod(v, nullptr));
        } else if (std::strcmp(a, "--pack-dir") == 0) {
            const char* v = need_val(a);
            if (!v) return false;
            cfg.pack_dir = v;
        } else if (std::strcmp(a, "--jar-path") == 0) {
            const char* v = need_val(a);
            if (!v) return false;
            cfg.jar_path = v;
        } else if (std::strcmp(a, "--no-occlusion") == 0) {
            cfg.occlusion_culling = false;
        } else if (std::strcmp(a, "--hud") == 0) {
            cfg.show_hud_in_bench = true;
        } else if (std::strcmp(a, "--json") == 0) {
            cfg.json_output = true;
        } else {
            std::fprintf(stderr, "Unknown argument: %s\n", a);
            return false;
        }
    }
    return true;
}

}  // namespace ss
