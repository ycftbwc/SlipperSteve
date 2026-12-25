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

int mc_hex_to_color_code(char h) {
    if (h >= '0' && h <= '9') return h - '0';
    if (h >= 'a' && h <= 'f') return 10 + (h - 'a');
    if (h >= 'A' && h <= 'F') return 10 + (h - 'A');
    return -1;
}

int parse_mc_color_code(std::string_view raw) {
    int last_active = -1;
    int last_seen = -1;
    for (size_t i = 0; i < raw.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        size_t code_pos = std::string::npos;
        if (c == 0xC2u && i + 2 < raw.size() && static_cast<unsigned char>(raw[i + 1]) == 0xA7u) {
            code_pos = i + 2;
        } else if (c == 0xA7u && i + 1 < raw.size()) {
            code_pos = i + 1;
        } else if (c == '\\' && i + 6 < raw.size() && raw[i + 1] == 'u' &&
                   raw[i + 2] == '0' && raw[i + 3] == '0' &&
                   (raw[i + 4] == 'a' || raw[i + 4] == 'A') && raw[i + 5] == '7') {
            code_pos = i + 6;
        }
        if (code_pos != std::string::npos) {
            const char h = raw[code_pos];
            const int code = mc_hex_to_color_code(h);
            if (code >= 0) {
                last_active = code;
                last_seen = code;
            } else if (h == 'r' || h == 'R') {
                last_active = -1;
            }
            i = code_pos;
        }
    }
    return (last_active >= 0) ? last_active : last_seen;
}

int mc_json_color_name_to_code(std::string_view name) {
    if (name == "black") return 0;
    if (name == "dark_blue") return 1;
    if (name == "dark_green") return 2;
    if (name == "dark_aqua") return 3;
    if (name == "dark_red") return 4;
    if (name == "dark_purple") return 5;
    if (name == "gold") return 6;
    if (name == "gray") return 7;
    if (name == "dark_gray") return 8;
    if (name == "blue") return 9;
    if (name == "green") return 10;
    if (name == "aqua") return 11;
    if (name == "red") return 12;
    if (name == "light_purple") return 13;
    if (name == "yellow") return 14;
    if (name == "white") return 15;
    return -1;
}

int extract_chat_color_code(std::string_view raw) {
    const int sec = parse_mc_color_code(raw);
    if (sec >= 0) return sec;
    if (raw.empty() || (raw.front() != '{' && raw.front() != '[')) return -1;

    int best = -1;
    size_t pos = 0;
    while ((pos = raw.find("\"color\"", pos)) != std::string::npos) {
        pos += 7;
        while (pos < raw.size() && (raw[pos] == ' ' || raw[pos] == '\t' || raw[pos] == '\r' || raw[pos] == '\n')) ++pos;
        if (pos >= raw.size() || raw[pos] != ':') continue;
        ++pos;
        while (pos < raw.size() && (raw[pos] == ' ' || raw[pos] == '\t' || raw[pos] == '\r' || raw[pos] == '\n')) ++pos;
        if (pos >= raw.size() || raw[pos] != '"') continue;
        ++pos;
        const size_t qend = raw.find('"', pos);
        if (qend == std::string::npos) break;
        const int c = mc_json_color_name_to_code(raw.substr(pos, qend - pos));
        if (c >= 0) {
            if (c != 15 || best < 0) best = c;
        }
        pos = qend + 1;
    }
    return best;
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
    uuid_cache.clear();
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
    ++sidebar_version;
    ++tab_version;
}

void HudState::on_respawn() {
    actionbar_text.clear();
    actionbar_until_ns = 0;
    title_text.clear();
    subtitle_text.clear();
    title_until_ns = 0;
    title_stay_ticks = 70;
    ++sidebar_version;
    ++tab_version;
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
                    std::string clean_name = strip_mc_formatting(uname);
                    std::string clean_disp = has_disp ? decode_chat_or_plain(disp_json) : clean_name;
                    if (clean_name.empty()) clean_name = clean_disp;
                    int8_t dcol = has_disp ? static_cast<int8_t>(extract_chat_color_code(disp_json)) : -1;
                    if (dcol < 0) dcol = static_cast<int8_t>(parse_mc_color_code(uname));
                    dst->name = std::move(clean_name);
                    dst->gamemode = gm;
                    dst->ping_ms = ping;
                    dst->display_name = std::move(clean_disp);
                    dst->display_color = dcol;
                    if (!dst->name.empty() || dcol >= 0) {
                        auto& cached = uuid_cache[uuid];
                        if (!dst->name.empty()) cached.name = dst->name;
                        if (dcol >= 0) cached.display_color = dcol;
                    }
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
                    const int8_t dcol = has_disp ? static_cast<int8_t>(extract_chat_color_code(disp_json)) : -1;
                    if (auto it = find_or_end(); it != tab_players.end()) {
                        it->display_name = has_disp ? decode_chat_or_plain(disp_json) : it->name;
                        it->display_color = dcol;
                    }
                    if (auto cit = uuid_cache.find(uuid); cit != uuid_cache.end()) {
                        cit->second.display_color = dcol;
                    }
                } else if (action == 4) {
                    if (auto it = find_or_end(); it != tab_players.end()) tab_players.erase(it);
                } else {
                    return true;
                }
            }
            ++tab_version;
            return true;
        }
        case p47::kS_PlayerListHeaderFooter: {
            std::string hdr, ftr;
            if (r.read_string(hdr) && r.read_string(ftr)) {
                tab_header = decode_chat_or_plain(hdr);
                tab_footer = decode_chat_or_plain(ftr);
                ++tab_version;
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
                ++sidebar_version;
            } else if (action == 0 || action == 2) {
                std::string disp, type;
                if (r.read_string(disp) && r.read_string(type)) {
                    auto& obj = objectives[name];
                    obj.name = name;
                    obj.display_text = decode_chat_or_plain(disp);
                    ++sidebar_version;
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
                ++sidebar_version;
            } else if (r.read_varint(val)) {
                if (!obj_name.empty()) {
                    auto& obj = objectives[obj_name];
                    if (obj.name.empty()) obj.name = obj_name;
                    obj.scores[item] = val;
                    ++sidebar_version;
                }
            }
            return true;
        }
        case p47::kS_DisplayScoreboard: {
            int8_t pos = 0;
            std::string obj_name;
            if (r.read_i8(pos) && r.read_string(obj_name)) {
                if (pos == 1) {
                    sidebar_objective = obj_name;
                    ++sidebar_version;
                }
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
                ++sidebar_version;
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
                const int pcol = parse_mc_color_code(prefix);
                if (pcol >= 0) {
                    tm.color = static_cast<int8_t>(pcol);
                } else if (col >= 0 && col < 16) {
                    tm.color = col;
                } else {
                    tm.color = -1;
                }
                ++sidebar_version;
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
                        if (auto mit = member_to_team.find(m); mit != member_to_team.end() && mit->second != tname) {
                            if (auto old_it = teams.find(mit->second); old_it != teams.end()) {
                                std::erase(old_it->second.members, m);
                            }
                        }
                        if (std::find(tm.members.begin(), tm.members.end(), m) == tm.members.end()) {
                            tm.members.push_back(m);
                        }
                        member_to_team[m] = tname;
                    }
                }
                ++sidebar_version;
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
        if (std::memcmp(tp.uuid.data(), uuid, 16u) == 0 && !tp.name.empty()) {
            return tp.name;
        }
    }
    std::array<uint8_t, 16> key{};
    std::memcpy(key.data(), uuid, 16u);
    if (auto it = uuid_cache.find(key); it != uuid_cache.end()) {
        return it->second.name;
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

uint32_t HudState::player_display_color(const uint8_t uuid[16]) const {
    for (const auto& tp : tab_players) {
        if (std::memcmp(tp.uuid.data(), uuid, 16u) == 0 && tp.display_color >= 0) {
            return mc_color_rgba(tp.display_color);
        }
    }
    std::array<uint8_t, 16> key{};
    std::memcpy(key.data(), uuid, 16u);
    if (auto it = uuid_cache.find(key); it != uuid_cache.end() && it->second.display_color >= 0) {
        return mc_color_rgba(it->second.display_color);
    }
    return 0;
}

uint32_t HudState::team_color_for(std::string_view player_name) const {
    if (player_name.empty()) return 0;
    auto mit = member_to_team.find(std::string(player_name));
    if (mit == member_to_team.end()) return 0;
    auto tit = teams.find(mit->second);
    if (tit == teams.end()) return 0;
    return mc_color_rgba(tit->second.color);
}

std::string HudState::team_prefix_for(std::string_view player_name) const {
    if (player_name.empty()) return {};
    auto mit = member_to_team.find(std::string(player_name));
    if (mit == member_to_team.end()) return {};
    auto tit = teams.find(mit->second);
    if (tit == teams.end()) return {};
    std::string clean = strip_mc_formatting(tit->second.prefix);
    bool any_non_space = false;
    for (char c : clean) {
        if (c != ' ') { any_non_space = true; break; }
    }
    if (!any_non_space) return {};
    if (clean.size() > 16u) clean.resize(16u);
    return clean;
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
