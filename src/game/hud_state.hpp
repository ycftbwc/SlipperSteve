#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ss {

struct TabPlayer {
    std::array<uint8_t, 16> uuid{};
    std::string name;
    std::string display_name;
    int8_t display_color = -1;
    int32_t gamemode = 0;
    int32_t ping_ms = 0;
};

struct CachedPlayerMeta {
    std::string name;
    int8_t display_color = -1;
};

struct UuidHash {
    size_t operator()(const std::array<uint8_t, 16>& u) const noexcept {
        uint64_t a = 0, b = 0;
        std::memcpy(&a, u.data(), 8);
        std::memcpy(&b, u.data() + 8, 8);
        return static_cast<size_t>(a ^ (b * 0x9E3779B97F4A7C15ULL));
    }
};

struct ScoreboardObjective {
    std::string name;
    std::string display_text;
    std::map<std::string, int32_t> scores;
};

struct ScoreboardTeam {
    std::string name;
    std::string prefix;
    std::string suffix;
    int8_t color = -1;
    std::vector<std::string> members;
};

struct SidebarLine {
    std::string text;
    int32_t score = 0;
};

/// Decodes Protocol 47 Tab List (S38/S47), Scoreboard/Teams (S3B..S3E), Title (S45), and ActionBar (S02).
class HudState {
public:
    std::vector<TabPlayer> tab_players;
    std::unordered_map<std::array<uint8_t, 16>, CachedPlayerMeta, UuidHash> uuid_cache;
    std::string tab_header;
    std::string tab_footer;

    std::unordered_map<std::string, ScoreboardObjective> objectives;
    std::unordered_map<std::string, ScoreboardTeam> teams;
    std::unordered_map<std::string, std::string> member_to_team;
    std::string sidebar_objective;

    std::string actionbar_text;
    uint64_t actionbar_until_ns = 0;
    std::string title_text;
    std::string subtitle_text;
    uint64_t title_until_ns = 0;
    int32_t title_stay_ticks = 70;
    uint64_t sidebar_version = 1;
    uint64_t tab_version = 1;

    void clear();
    void on_respawn();
    bool handle_packet(int32_t id, const uint8_t* data, size_t size, uint64_t now_ns_val);
    void set_actionbar(std::string_view text, uint64_t now_ns_val);

    std::string lookup_player_name(const uint8_t uuid[16]) const;
    bool is_player_spectator(const uint8_t uuid[16]) const;
    int32_t lookup_self_ping(std::string_view self_name) const;
    uint32_t player_display_color(const uint8_t uuid[16]) const;
    uint32_t team_color_for(std::string_view player_name) const;
    std::string team_prefix_for(std::string_view player_name) const;
    void build_sidebar(std::string& out_title, std::vector<SidebarLine>& out_lines) const;
};

/// Maps Minecraft color index (0..15) or hex char ('0'..'f') to 0xAARRGGBB color.
uint32_t mc_color_rgba(int code);

}  // namespace ss
