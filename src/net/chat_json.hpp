#pragma once

#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ss {

// Strips Minecraft section-sign formatting codes (§x / \xC2\xA7 x) for clean ASCII/log output.
inline std::string strip_mc_formatting(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (c == 0xC2u && i + 1 < s.size() && static_cast<unsigned char>(s[i + 1]) == 0xA7u) {
            i += (i + 2 < s.size()) ? 3 : 2;
            continue;
        }
        if (c == 0xA7u) {
            i += (i + 1 < s.size()) ? 2 : 1;
            continue;
        }
        out.push_back(static_cast<char>(c));
        ++i;
    }
    return out;
}

namespace detail {

inline void append_utf8(uint32_t cp, std::string& out) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

struct JsonCursor {
    const char* p;
    const char* end;

    void skip_ws() {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p;
    }

    bool parse_string(std::string& out) {
        skip_ws();
        if (p >= end || *p != '"') return false;
        ++p;
        out.clear();
        while (p < end) {
            char c = *p++;
            if (c == '"') return true;
            if (c == '\\') {
                if (p >= end) return false;
                char e = *p++;
                switch (e) {
                    case '"': case '\\': case '/': out.push_back(e); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        if (end - p < 4) return false;
                        uint32_t cp = 0;
                        for (int i = 0; i < 4; ++i) {
                            char h = p[i];
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(h - 'A' + 10);
                            else return false;
                        }
                        p += 4;
                        append_utf8(cp, out);
                        break;
                    }
                    default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool skip_value(int depth) {
        if (depth > 32) return false;
        skip_ws();
        if (p >= end) return false;
        char c = *p;
        if (c == '"') {
            std::string dummy;
            return parse_string(dummy);
        }
        if (c == '{') {
            ++p;
            skip_ws();
            if (p < end && *p == '}') { ++p; return true; }
            while (p < end) {
                std::string k;
                if (!parse_string(k)) return false;
                skip_ws();
                if (p >= end || *p != ':') return false;
                ++p;
                if (!skip_value(depth + 1)) return false;
                skip_ws();
                if (p < end && *p == ',') { ++p; continue; }
                if (p < end && *p == '}') { ++p; return true; }
                return false;
            }
            return false;
        }
        if (c == '[') {
            ++p;
            skip_ws();
            if (p < end && *p == ']') { ++p; return true; }
            while (p < end) {
                if (!skip_value(depth + 1)) return false;
                skip_ws();
                if (p < end && *p == ',') { ++p; continue; }
                if (p < end && *p == ']') { ++p; return true; }
                return false;
            }
            return false;
        }
        while (p < end && *p != ',' && *p != '}' && *p != ']' &&
               !std::isspace(static_cast<unsigned char>(*p))) {
            ++p;
        }
        return true;
    }

    bool extract_component(std::string& out, int depth) {
        if (depth > 32) return false;
        skip_ws();
        if (p >= end) return false;

        if (*p == '"') {
            std::string s;
            if (!parse_string(s)) return false;
            out.append(s);
            return true;
        }
        if (*p == '[') {
            ++p;
            skip_ws();
            if (p < end && *p == ']') { ++p; return true; }
            while (p < end) {
                if (!extract_component(out, depth + 1)) return false;
                skip_ws();
                if (p < end && *p == ',') { ++p; continue; }
                if (p < end && *p == ']') { ++p; return true; }
                return false;
            }
            return false;
        }
        if (*p == '{') {
            ++p;
            skip_ws();
            if (p < end && *p == '}') { ++p; return true; }
            std::string text_part;
            std::string translate_key;
            std::vector<std::string> with_parts;
            std::string extra_part;

            while (p < end) {
                std::string key;
                if (!parse_string(key)) return false;
                skip_ws();
                if (p >= end || *p != ':') return false;
                ++p;
                if (key == "text") {
                    std::string tmp;
                    if (!extract_component(tmp, depth + 1)) return false;
                    text_part.append(tmp);
                } else if (key == "translate") {
                    skip_ws();
                    if (p < end && *p == '"') {
                        if (!parse_string(translate_key)) return false;
                    } else if (!skip_value(depth + 1)) {
                        return false;
                    }
                } else if (key == "with") {
                    skip_ws();
                    if (p < end && *p == '[') {
                        ++p;
                        skip_ws();
                        if (p < end && *p == ']') {
                            ++p;
                        } else {
                            while (p < end) {
                                std::string item;
                                if (!extract_component(item, depth + 1)) return false;
                                with_parts.push_back(std::move(item));
                                skip_ws();
                                if (p < end && *p == ',') { ++p; continue; }
                                if (p < end && *p == ']') { ++p; break; }
                                return false;
                            }
                        }
                    } else if (!skip_value(depth + 1)) {
                        return false;
                    }
                } else if (key == "extra") {
                    if (!extract_component(extra_part, depth + 1)) return false;
                } else {
                    if (!skip_value(depth + 1)) return false;
                }

                skip_ws();
                if (p < end && *p == ',') { ++p; continue; }
                if (p < end && *p == '}') { ++p; break; }
                return false;
            }

            if (!text_part.empty()) {
                out.append(text_part);
            } else if (!translate_key.empty()) {
                if (translate_key == "chat.type.text" && with_parts.size() >= 2) {
                    out.append("<").append(with_parts[0]).append("> ").append(with_parts[1]);
                } else if ((translate_key == "multiplayer.player.joined" ||
                            translate_key == "multiplayer.player.left") &&
                           !with_parts.empty()) {
                    out.append(with_parts[0])
                        .append(translate_key == "multiplayer.player.joined" ? " joined" : " left");
                } else {
                    out.append(translate_key);
                    for (size_t i = 0; i < with_parts.size(); ++i) {
                        out.append(i == 0 ? ": " : ", ").append(with_parts[i]);
                    }
                }
            }
            out.append(extra_part);
            return true;
        }
        // Primitive number/bool/null
        const char* start = p;
        if (!skip_value(depth + 1)) return false;
        out.append(start, static_cast<size_t>(p - start));
        return true;
    }
};

}  // namespace detail

inline std::string parse_chat_component(std::string_view json_str) {
    if (json_str.empty()) return {};
    detail::JsonCursor cur{json_str.data(), json_str.data() + json_str.size()};
    std::string raw;
    if (!cur.extract_component(raw, 0)) {
        return strip_mc_formatting(json_str);
    }
    return strip_mc_formatting(raw);
}

}  // namespace ss
