#include "game/hud_state.hpp"

#include "net/byte_buf.hpp"
#include "net/chat_json.hpp"
#include "net/protocol47.hpp"

#include <algorithm>
#include <cstring>

namespace ss {

namespace {

constexpr uint32_t kMcPalette[16] = {
    0xFF1A1A1Au,  // 0 black
    0xFF0000AAu,  // 1 dark_blue
    0xFF00AA00u,  // 2 dark_green
    0xFF00AAAAu,  // 3 dark_aqua
    0xFFAA0000u,  // 4 dark_red
    0xFFAA00AAu,  // 5 dark_purple
    0xFFFFAA00u,  // 6 gold
    0xFFAAAAAAu,  // 7 gray
    0xFF555555u,  // 8 dark_gray
    0xFF5555FFu,  // 9 blue
    0xFF55FF55u,  // a green
    0xFF55FFFFu,  // b aqua
    0xFFFF5555u,  // c red
    0xFFFF55FFu,  // d light_purple
    0xFFFFFF55u,  // e yellow
    0xFFFFFFFFu,  // f white
};

int parse_first_mc_color_code(std::string_view raw) {
    for (size_t i = 0; i < raw.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        size_t code_pos = std::string::npos;
        if (c == 0xC2u && i + 2 < raw.size() && static_cast<unsigned char>(raw[i + 1]) == 0xA7u) {
            code_pos = i + 2;
        } else if (c == 0xA7u && i + 1 < raw.size()) {
            code_pos = i + 1;
        }
        if (code_pos != std::string::npos) {
            const char h = raw[code_pos];
            if (h >= '0' && h <= '9') return h - '0';
            if (h >= 'a' && h <= 'f') return 10 + (h - 'a');
            if (h >= 'A' && h <= 'F') return 10 + (h - 'A');
        }
    }
    return -1;
}

std::string decode_chat_or_plain(const std::string& raw) {
    if (!raw.empty() && (raw.front() == '{' || raw.front() == '[' || raw.front() == '"')) {
        return parse_chat_component(raw);
    }
    return strip_mc_formatting(raw);
}

}  // namespace

uint32_t mc_color_rgba(int code) {
    if (code < 0 || code >= 16) return 0;
    return kMcPalette[code];
}

void HudState::clear() {
    tab_players.clear();
    tab_header.clear();
    tab_footer.clear();
    objectives.clear();
    teams.clear();
    member_to_team.clear();
    sidebar_objective.clear();
    actionbar_text.clear();
    actionbar_until_ns = 0;
    title_text.clear();
    subtitle_text.clear();
    title_until_ns = 0;
    title_stay_ticks = 70;
}

void HudState::set_actionbar(std::string_view text, uint64_t now_ns_val) {
    actionbar_text.assign(text);
    actionbar_until_ns = now_ns_val + 2500000000ULL;
}

bool HudState::handle_packet(int32_t id, const uint8_t* data, size_t size, uint64_t now_ns_val) {
    ByteReader r(data, size);
    switch (id) {
        case p47::kS_PlayerListItem: {
            int32_t action = 0, count = 0;
            if (!r.read_varint(action) || !r.read_varint(count) || count < 0 || count > 2048) return true;
            for (int32_t i = 0; i < count; ++i) {
                if (r.remaining() < 16u) return true;
                std::array<uint8_t, 16> uuid{};
                std::memcpy(uuid.data(), r.cursor(), 16u);
                r.skip(16u);

                auto find_or_end = [&]() {
                    return std::find_if(tab_players.begin(), tab_players.end(),
                                        [&](const TabPlayer& tp) { return tp.uuid == uuid; });
                };

                if (action == 0) {
                    std::string uname;
                    int32_t prop_cnt = 0;
                    if (!r.read_string(uname) || !r.read_varint(prop_cnt) || prop_cnt < 0 || prop_cnt > 64) {
                        return true;
                    }
                    for (int32_t p = 0; p < prop_cnt; ++p) {
                        std::string pn, pv, ps;
                        bool has_sig = false;
                        if (!r.read_string(pn) || !r.read_string(pv) || !r.read_bool(has_sig)) return true;
                        if (has_sig && !r.read_string(ps)) return true;
                    }
                    int32_t gm = 0, ping = 0;
                    bool has_disp = false;
                    std::string disp_json;
                    if (!r.read_varint(gm) || !r.read_varint(ping) || !r.read_bool(has_disp)) return true;
                    if (has_disp && !r.read_string(disp_json)) return true;

                    auto it = find_or_end();
                    TabPlayer* dst = (it == tab_players.end()) ? &tab_players.emplace_back() : &(*it);
                    dst->uuid = uuid;
                    dst->name = strip_mc_formatting(uname);
                    dst->gamemode = gm;
                    dst->ping_ms = ping;
                    dst->display_name = has_disp ? decode_chat_or_plain(disp_json) : dst->name;
                } else if (action == 1) {
                    int32_t gm = 0;
                    if (!r.read_varint(gm)) return true;
                    if (auto it = find_or_end(); it != tab_players.end()) it->gamemode = gm;
                } else if (action == 2) {
                    int32_t ping = 0;
                    if (!r.read_varint(ping)) return true;
                    if (auto it = find_or_end(); it != tab_players.end()) it->ping_ms = ping;
                } else if (action == 3) {
                    bool has_disp = false;
                    std::string disp_json;
                    if (!r.read_bool(has_disp)) return true;
                    if (has_disp && !r.read_string(disp_json)) return true;
                    if (auto it = find_or_end(); it != tab_players.end()) {
                        it->display_name = has_disp ? decode_chat_or_plain(disp_json) : it->name;
                    }
                } else if (action == 4) {
                    if (auto it = find_or_end(); it != tab_players.end()) tab_players.erase(it);
                } else {
                    return true;
                }
            }
            return true;
        }
        case p47::kS_PlayerListHeaderFooter: {
            std::string hdr, ftr;
            if (r.read_string(hdr) && r.read_string(ftr)) {
                tab_header = decode_chat_or_plain(hdr);
                tab_footer = decode_chat_or_plain(ftr);
            }
            return true;
        }
        case p47::kS_ScoreboardObjective: {
            std::string name;
            int8_t action = 0;
            if (!r.read_string(name) || !r.read_i8(action)) return true;
            if (action == 1) {
                objectives.erase(name);
                if (sidebar_objective == name) sidebar_objective.clear();
            } else if (action == 0 || action == 2) {
                std::string disp, type;
                if (r.read_string(disp) && r.read_string(type)) {
                    auto& obj = objectives[name];
                    obj.name = name;
                    obj.display_text = decode_chat_or_plain(disp);
                }
            }
            return true;
        }
        case p47::kS_UpdateScore: {
            std::string item, obj_name;
            int32_t action = 0, val = 0;
            if (!r.read_string(item) || !r.read_varint(action) || !r.read_string(obj_name)) return true;
            if (action == 1) {
                if (obj_name.empty()) {
                    for (auto& [k, obj] : objectives) {
                        (void)k;
                        obj.scores.erase(item);
                    }
                } else if (auto it = objectives.find(obj_name); it != objectives.end()) {
                    it->second.scores.erase(item);
                }
            } else if (r.read_varint(val)) {
                if (!obj_name.empty()) {
                    auto& obj = objectives[obj_name];
                    if (obj.name.empty()) obj.name = obj_name;
                    obj.scores[item] = val;
                }
            }
            return true;
        }
        case p47::kS_DisplayScoreboard: {
            int8_t pos = 0;
            std::string obj_name;
            if (r.read_i8(pos) && r.read_string(obj_name)) {
                if (pos == 1) sidebar_objective = obj_name;
            }
            return true;
        }
        case p47::kS_Teams: {
            std::string tname;
            int8_t mode = 0;
            if (!r.read_string(tname) || !r.read_i8(mode)) return true;
            if (mode == 1) {
                if (auto it = teams.find(tname); it != teams.end()) {
                    for (const auto& m : it->second.members) {
                        if (auto mit = member_to_team.find(m); mit != member_to_team.end() && mit->second == tname) {
                            member_to_team.erase(mit);
                        }
                    }
                    teams.erase(it);
                }
                return true;
            }
            ScoreboardTeam& tm = teams[tname];
            tm.name = tname;
            if (mode == 0 || mode == 2) {
                std::string disp, prefix, suffix, ntvis;
                int8_t ff = 0, col = -1;
                if (!r.read_string(disp) || !r.read_string(prefix) || !r.read_string(suffix) ||
                    !r.read_i8(ff) || !r.read_string(ntvis) || !r.read_i8(col)) {
                    return true;
                }
                tm.prefix = prefix;
                tm.suffix = suffix;
                tm.color = (col >= 0 && col < 16) ? col : static_cast<int8_t>(parse_first_mc_color_code(prefix));
            }
            if (mode == 0 || mode == 3 || mode == 4) {
                int32_t cnt = 0;
                if (!r.read_varint(cnt) || cnt < 0 || cnt > 4096) return true;
                for (int32_t i = 0; i < cnt; ++i) {
                    std::string m;
                    if (!r.read_string(m)) break;
                    if (mode == 4) {
                        std::erase(tm.members, m);
                        if (auto mit = member_to_team.find(m); mit != member_to_team.end() && mit->second == tname) {
                            member_to_team.erase(mit);
                        }
                    } else {
                        if (std::find(tm.members.begin(), tm.members.end(), m) == tm.members.end()) {
                            tm.members.push_back(m);
                        }
                        member_to_team[m] = tname;
                    }
                }
            }
            return true;
        }
        case p47::kS_Title: {
            int32_t action = 0;
            if (!r.read_varint(action)) return true;
            if (action == 0 || action == 1) {
                std::string raw;
                if (r.read_string(raw)) {
                    if (action == 0) {
                        title_text = decode_chat_or_plain(raw);
                        title_until_ns = now_ns_val + static_cast<uint64_t>(std::max(20, title_stay_ticks)) * 50000000ULL;
                    } else {
                        subtitle_text = decode_chat_or_plain(raw);
                        title_until_ns = now_ns_val + static_cast<uint64_t>(std::max(20, title_stay_ticks)) * 50000000ULL;
                    }
                }
            } else if (action == 2) {
                int32_t fi = 10, st = 70, fo = 20;
                if (r.read_i32(fi) && r.read_i32(st) && r.read_i32(fo)) {
                    title_stay_ticks = std::clamp(fi + st + fo, 20, 400);
                }
            } else if (action == 3 || action == 4) {
                title_text.clear();
                subtitle_text.clear();
                title_until_ns = 0;
            }
            return true;
        }
        default:
            return false;
    }
}

std::string HudState::lookup_player_name(const uint8_t uuid[16]) const {
    for (const auto& tp : tab_players) {
        if (std::memcmp(tp.uuid.data(), uuid, 16u) == 0) {
            return tp.name;
        }
    }
    return {};
}

bool HudState::is_player_spectator(const uint8_t uuid[16]) const {
    for (const auto& tp : tab_players) {
        if (std::memcmp(tp.uuid.data(), uuid, 16u) == 0) {
            return tp.gamemode == 3;
        }
    }
    return false;
}

int32_t HudState::lookup_self_ping(std::string_view self_name) const {
    for (const auto& tp : tab_players) {
        if (tp.name == self_name) {
            return tp.ping_ms;
        }
    }
    return -1;
}

uint32_t HudState::team_color_for(std::string_view player_name) const {
    if (player_name.empty()) return 0;
    auto mit = member_to_team.find(std::string(player_name));
    if (mit == member_to_team.end()) return 0;
    auto tit = teams.find(mit->second);
    if (tit == teams.end()) return 0;
    return mc_color_rgba(tit->second.color);
}

void HudState::build_sidebar(std::string& out_title, std::vector<SidebarLine>& out_lines) const {
    out_title.clear();
    out_lines.clear();
    if (sidebar_objective.empty()) return;
    auto it = objectives.find(sidebar_objective);
    if (it == objectives.end()) return;

    out_title = it->second.display_text;
    out_lines.reserve(it->second.scores.size());
    for (const auto& [entry, score] : it->second.scores) {
        std::string full = entry;
        if (auto mit = member_to_team.find(entry); mit != member_to_team.end()) {
            if (auto tit = teams.find(mit->second); tit != teams.end()) {
                full = tit->second.prefix + entry + tit->second.suffix;
            }
        }
        out_lines.push_back({strip_mc_formatting(full), score});
    }
    std::sort(out_lines.begin(), out_lines.end(), [](const SidebarLine& a, const SidebarLine& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.text < b.text;
    });
    if (out_lines.size() > 15u) out_lines.resize(15u);
}

}  // namespace ss
