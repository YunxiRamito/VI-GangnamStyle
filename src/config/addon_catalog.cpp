#include "addon_catalog.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

namespace vidance {

namespace {

// ---------------------------------------------------------------------------
// String / UTF-8 / Filesystem helpers
// ---------------------------------------------------------------------------

std::string trim_ascii(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS,
        s.data(), static_cast<int>(s.size()),
        nullptr, 0
    );
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS,
        s.data(), static_cast<int>(s.size()),
        out.data(), needed
    );
    return out;
}

bool read_file_bytes(const std::wstring& path, std::string& out) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) {
        return false;
    }
    if (std::fseek(f, 0, SEEK_END) != 0) {
        std::fclose(f);
        return false;
    }
    const long size = std::ftell(f);
    if (size < 0 || size > 16 * 1024 * 1024) {
        std::fclose(f);
        return false;
    }
    std::rewind(f);
    out.resize(static_cast<size_t>(size));
    if (size > 0 && std::fread(out.data(), 1, static_cast<size_t>(size), f) != static_cast<size_t>(size)) {
        std::fclose(f);
        out.clear();
        return false;
    }
    std::fclose(f);
    return true;
}

bool file_exists_regular(const std::wstring& path) {
    if (path.empty()) {
        return false;
    }
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool is_safe_addon_id(const std::string& id) {
    if (id.empty() || id.size() > 128) {
        return false;
    }
    for (unsigned char c : id) {
        if (c < 0x20 || c == '/' || c == '\\' || c == ':' || c == '*' ||
            c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            return false;
        }
    }
    if (id == "." || id == "..") {
        return false;
    }
    return true;
}

bool is_safe_relative_asset_path(const std::string& rel) {
    if (rel.empty()) {
        return true;
    }
    // Reject leading slashes, drive letters / colons, NUL / control chars
    if (rel[0] == '/' || rel[0] == '\\') {
        return false;
    }
    for (unsigned char c : rel) {
        if (c < 0x20 || c == ':') {
            return false;
        }
    }
    // Split on '/' and '\' and reject any ".." segment
    size_t i = 0;
    while (i < rel.size()) {
        size_t j = i;
        while (j < rel.size() && rel[j] != '/' && rel[j] != '\\') {
            ++j;
        }
        const size_t seg_len = j - i;
        if (seg_len == 2 && rel[i] == '.' && rel[i + 1] == '.') {
            return false;
        }
        i = (j < rel.size()) ? (j + 1) : j;
    }
    return true;
}

std::wstring join_addon_path(const std::wstring& addon_dir, const std::string& rel) {
    std::wstring wrel = utf8_to_wide(rel);
    if (wrel.empty()) {
        return {};
    }
    for (wchar_t& ch : wrel) {
        if (ch == L'/') {
            ch = L'\\';
        }
    }
    std::wstring result = addon_dir;
    if (!result.empty() && result.back() != L'\\' && result.back() != L'/') {
        result.push_back(L'\\');
    }
    result += wrel;
    return result;
}

// ---------------------------------------------------------------------------
// Minimal self-contained JSON parser
// ---------------------------------------------------------------------------

struct JsonValue;
using JsonObject = std::unordered_map<std::string, JsonValue>;
using JsonArray = std::vector<JsonValue>;

struct JsonValue {
    std::variant<std::nullptr_t, bool, double, std::string, JsonArray, JsonObject> data{nullptr};

    bool is_null() const noexcept { return std::holds_alternative<std::nullptr_t>(data); }
    bool is_bool() const noexcept { return std::holds_alternative<bool>(data); }
    bool is_number() const noexcept { return std::holds_alternative<double>(data); }
    bool is_string() const noexcept { return std::holds_alternative<std::string>(data); }
    bool is_array() const noexcept { return std::holds_alternative<JsonArray>(data); }
    bool is_object() const noexcept { return std::holds_alternative<JsonObject>(data); }

    bool as_bool(bool def = false) const noexcept {
        return is_bool() ? std::get<bool>(data) : def;
    }
    double as_number(double def = 0.0) const noexcept {
        return is_number() ? std::get<double>(data) : def;
    }
    const std::string& as_string() const {
        return std::get<std::string>(data);
    }
    const JsonObject& as_object() const {
        return std::get<JsonObject>(data);
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& src) : src_(src) {
        // Strip UTF-8 BOM if present
        if (src_.size() >= 3 &&
            static_cast<unsigned char>(src_[0]) == 0xEF &&
            static_cast<unsigned char>(src_[1]) == 0xBB &&
            static_cast<unsigned char>(src_[2]) == 0xBF) {
            pos_ = 3;
        }
    }

    bool parse(JsonValue& out) {
        skip_ws();
        if (!parse_value(out, 0)) {
            return false;
        }
        skip_ws();
        return pos_ == src_.size();
    }

private:
    static constexpr int kMaxDepth = 64;

    void skip_ws() noexcept {
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool parse_value(JsonValue& out, int depth) {
        if (depth > kMaxDepth) {
            return false;
        }
        skip_ws();
        if (pos_ >= src_.size()) {
            return false;
        }
        const char c = src_[pos_];
        if (c == '{') return parse_object(out, depth + 1);
        if (c == '[') return parse_array(out, depth + 1);
        if (c == '"') {
            std::string s;
            if (!parse_string(s)) return false;
            out.data = std::move(s);
            return true;
        }
        if (c == 't') {
            if (src_.compare(pos_, 4, "true") == 0) {
                pos_ += 4;
                out.data = true;
                return true;
            }
            return false;
        }
        if (c == 'f') {
            if (src_.compare(pos_, 5, "false") == 0) {
                pos_ += 5;
                out.data = false;
                return true;
            }
            return false;
        }
        if (c == 'n') {
            if (src_.compare(pos_, 4, "null") == 0) {
                pos_ += 4;
                out.data = nullptr;
                return true;
            }
            return false;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return parse_number(out);
        }
        return false;
    }

    static void append_utf8(std::string& dst, uint32_t cp) {
        if (cp <= 0x7Fu) {
            dst.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            dst.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            dst.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            dst.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0x10FFFFu) {
            dst.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            dst.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            dst.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    bool parse_hex4(uint32_t& out) {
        if (pos_ + 4 > src_.size()) {
            return false;
        }
        uint32_t val = 0;
        for (int i = 0; i < 4; ++i) {
            const char ch = src_[pos_++];
            val <<= 4;
            if (ch >= '0' && ch <= '9') val |= static_cast<uint32_t>(ch - '0');
            else if (ch >= 'a' && ch <= 'f') val |= static_cast<uint32_t>(ch - 'a' + 10);
            else if (ch >= 'A' && ch <= 'F') val |= static_cast<uint32_t>(ch - 'A' + 10);
            else return false;
        }
        out = val;
        return true;
    }

    bool parse_string(std::string& out) {
        if (pos_ >= src_.size() || src_[pos_] != '"') {
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            const unsigned char c = static_cast<unsigned char>(src_[pos_++]);
            if (c == '"') {
                return true;
            }
            if (c < 0x20) {
                return false;
            }
            if (c == '\\') {
                if (pos_ >= src_.size()) {
                    return false;
                }
                const char esc = src_[pos_++];
                switch (esc) {
                    case '"':  out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!parse_hex4(cp)) return false;
                        if (cp >= 0xD800u && cp <= 0xDBFFu) {
                            if (pos_ + 2 > src_.size() || src_[pos_] != '\\' || src_[pos_ + 1] != 'u') {
                                return false;
                            }
                            pos_ += 2;
                            uint32_t low = 0;
                            if (!parse_hex4(low) || low < 0xDC00u || low > 0xDFFFu) {
                                return false;
                            }
                            cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                        }
                        append_utf8(out, cp);
                        break;
                    }
                    default:
                        return false;
                }
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
        return false;
    }

    bool parse_number(JsonValue& out) {
        const size_t start = pos_;
        if (pos_ < src_.size() && src_[pos_] == '-') {
            ++pos_;
        }
        if (pos_ >= src_.size()) {
            return false;
        }
        if (src_[pos_] == '0') {
            ++pos_;
        } else if (src_[pos_] >= '1' && src_[pos_] <= '9') {
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
                ++pos_;
            }
        } else {
            return false;
        }
        if (pos_ < src_.size() && src_[pos_] == '.') {
            ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
                return false;
            }
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
                ++pos_;
            }
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) {
                ++pos_;
            }
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') {
                return false;
            }
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') {
                ++pos_;
            }
        }
        const std::string token = src_.substr(start, pos_ - start);
        char* end_ptr = nullptr;
        const double val = std::strtod(token.c_str(), &end_ptr);
        if (end_ptr != token.c_str() + token.size() || !std::isfinite(val)) {
            return false;
        }
        out.data = val;
        return true;
    }

    bool parse_array(JsonValue& out, int depth) {
        if (pos_ >= src_.size() || src_[pos_] != '[') {
            return false;
        }
        ++pos_;
        JsonArray arr;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            ++pos_;
            out.data = std::move(arr);
            return true;
        }
        while (pos_ < src_.size()) {
            JsonValue elem;
            if (!parse_value(elem, depth)) {
                return false;
            }
            arr.push_back(std::move(elem));
            skip_ws();
            if (pos_ < src_.size() && src_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < src_.size() && src_[pos_] == ']') {
                ++pos_;
                out.data = std::move(arr);
                return true;
            }
            return false;
        }
        return false;
    }

    bool parse_object(JsonValue& out, int depth) {
        if (pos_ >= src_.size() || src_[pos_] != '{') {
            return false;
        }
        ++pos_;
        JsonObject obj;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            ++pos_;
            out.data = std::move(obj);
            return true;
        }
        while (pos_ < src_.size()) {
            skip_ws();
            std::string key;
            if (!parse_string(key)) {
                return false;
            }
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != ':') {
                return false;
            }
            ++pos_;
            JsonValue val;
            if (!parse_value(val, depth)) {
                return false;
            }
            obj[std::move(key)] = std::move(val);
            skip_ws();
            if (pos_ < src_.size() && src_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < src_.size() && src_[pos_] == '}') {
                ++pos_;
                out.data = std::move(obj);
                return true;
            }
            return false;
        }
        return false;
    }

    const std::string& src_;
    size_t pos_ = 0;
};

const JsonValue* find_key(const JsonObject& obj, const char* key) {
    const auto it = obj.find(key);
    return (it != obj.end()) ? &it->second : nullptr;
}

bool parse_bool_ini(const std::string& s, bool& out) {
    const std::string lower = to_lower_ascii(trim_ascii(s));
    if (lower == "1" || lower == "true" || lower == "yes" || lower == "on") {
        out = true;
        return true;
    }
    if (lower == "0" || lower == "false" || lower == "no" || lower == "off") {
        out = false;
        return true;
    }
    return false;
}

bool parse_float_ini(const std::string& s, float& out) {
    const std::string t = trim_ascii(s);
    if (t.empty()) return false;
    char* end_ptr = nullptr;
    const float v = std::strtof(t.c_str(), &end_ptr);
    if (end_ptr != t.c_str() + t.size() || !std::isfinite(v)) {
        return false;
    }
    out = v;
    return true;
}

bool parse_int_ini(const std::string& s, int& out) {
    const std::string t = trim_ascii(s);
    if (t.empty()) return false;
    char* end_ptr = nullptr;
    const long v = std::strtol(t.c_str(), &end_ptr, 10);
    if (end_ptr != t.c_str() + t.size()) {
        return false;
    }
    out = static_cast<int>(v);
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// Hotkey spec parsing & formatting
// ---------------------------------------------------------------------------

bool parse_hotkey_binding(const std::string& spec, HotkeyBinding& out) {
    out = HotkeyBinding{};
    std::string s = trim_ascii(spec);
    if (s.empty()) {
        return true; // unbound
    }
    const std::string full_lower = to_lower_ascii(s);
    if (full_lower == "none" || full_lower == "unbound") {
        return true;
    }

    // Split on '+' into tokens: optional modifiers (Ctrl, Alt, Shift) + final main key
    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= s.size()) {
        size_t plus = s.find('+', start);
        if (plus == std::string::npos) {
            parts.push_back(trim_ascii(s.substr(start)));
            break;
        }
        parts.push_back(trim_ascii(s.substr(start, plus - start)));
        start = plus + 1;
    }
    if (parts.empty() || parts.back().empty()) {
        return false;
    }

    HotkeyBinding parsed{};
    for (size_t i = 0; i + 1 < parts.size(); ++i) {
        const std::string mod = to_lower_ascii(parts[i]);
        if (mod == "ctrl" || mod == "control") {
            if (parsed.ctrl) return false;
            parsed.ctrl = true;
        } else if (mod == "alt" || mod == "menu") {
            if (parsed.alt) return false;
            parsed.alt = true;
        } else if (mod == "shift") {
            if (parsed.shift) return false;
            parsed.shift = true;
        } else {
            return false;
        }
    }

    const std::string& main_raw = parts.back();
    const std::string lower = to_lower_ascii(main_raw);

    // Function keys F1..F12
    if (lower.size() >= 2 && lower[0] == 'f') {
        const std::string num_str = lower.substr(1);
        bool all_digits = !num_str.empty();
        for (char c : num_str) {
            if (!std::isdigit(static_cast<unsigned char>(c))) {
                all_digits = false;
                break;
            }
        }
        if (all_digits) {
            const int fn = std::atoi(num_str.c_str());
            if (fn >= 1 && fn <= 12) {
                parsed.vk = static_cast<uint32_t>(VK_F1 + (fn - 1));
                out = parsed;
                return true;
            }
            return false;
        }
    }

    // Single ASCII letter A..Z or digit 0..9
    if (main_raw.size() == 1) {
        const unsigned char ch = static_cast<unsigned char>(main_raw[0]);
        if (std::isalpha(ch)) {
            parsed.vk = static_cast<uint32_t>(std::toupper(ch));
            out = parsed;
            return true;
        }
        if (std::isdigit(ch)) {
            parsed.vk = static_cast<uint32_t>(ch);
            out = parsed;
            return true;
        }
        return false;
    }

    // Named keys matching Launcher VI workshop-menu-schema.js hotkeyKeys 1:1
    struct NamedKey { const char* name; uint32_t vk; };
    static constexpr NamedKey kNamedKeys[] = {
        {"space", VK_SPACE}, {"enter", VK_RETURN}, {"return", VK_RETURN},
        {"left", VK_LEFT}, {"right", VK_RIGHT}, {"up", VK_UP}, {"down", VK_DOWN},
        {"home", VK_HOME}, {"end", VK_END}, {"pageup", VK_PRIOR}, {"pagedown", VK_NEXT},
        {"insert", VK_INSERT}, {"delete", VK_DELETE},
        {"numpad0", VK_NUMPAD0}, {"numpad1", VK_NUMPAD1}, {"numpad2", VK_NUMPAD2},
        {"numpad3", VK_NUMPAD3}, {"numpad4", VK_NUMPAD4}, {"numpad5", VK_NUMPAD5},
        {"numpad6", VK_NUMPAD6}, {"numpad7", VK_NUMPAD7}, {"numpad8", VK_NUMPAD8},
        {"numpad9", VK_NUMPAD9},
        {"num0", VK_NUMPAD0}, {"num1", VK_NUMPAD1}, {"num2", VK_NUMPAD2},
        {"num3", VK_NUMPAD3}, {"num4", VK_NUMPAD4}, {"num5", VK_NUMPAD5},
        {"num6", VK_NUMPAD6}, {"num7", VK_NUMPAD7}, {"num8", VK_NUMPAD8},
        {"num9", VK_NUMPAD9},
        {"numpadadd", VK_ADD}, {"numpadsubtract", VK_SUBTRACT},
        {"numpadmultiply", VK_MULTIPLY}, {"numpaddivide", VK_DIVIDE},
        {"numpaddecimal", VK_DECIMAL}, {"numpadenter", VK_RETURN},
    };
    for (const auto& nk : kNamedKeys) {
        if (lower == nk.name) {
            parsed.vk = nk.vk;
            out = parsed;
            return true;
        }
    }

    // Hex VK code: 0x..
    if (lower.size() > 2 && lower[0] == '0' && lower[1] == 'x') {
        const std::string hex_part = lower.substr(2);
        for (char c : hex_part) {
            if (!std::isxdigit(static_cast<unsigned char>(c))) {
                return false;
            }
        }
        char* end_ptr = nullptr;
        const unsigned long val = std::strtoul(lower.c_str(), &end_ptr, 16);
        if (end_ptr == lower.c_str() + lower.size() && val >= 0x01ul && val <= 0xFEul) {
            parsed.vk = static_cast<uint32_t>(val);
            out = parsed;
            return true;
        }
        return false;
    }

    return false;
}

std::string format_hotkey_binding(const HotkeyBinding& b) {
    if (!b.bound()) {
        return {};
    }
    std::string out;
    if (b.ctrl) out += "Ctrl+";
    if (b.alt) out += "Alt+";
    if (b.shift) out += "Shift+";

    const uint32_t vk = b.vk;
    if (vk >= static_cast<uint32_t>(VK_F1) && vk <= static_cast<uint32_t>(VK_F12)) {
        out += "F" + std::to_string(vk - static_cast<uint32_t>(VK_F1) + 1);
    } else if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        out.push_back(static_cast<char>(vk));
    } else if (vk >= static_cast<uint32_t>(VK_NUMPAD0) && vk <= static_cast<uint32_t>(VK_NUMPAD9)) {
        out += "NumPad" + std::to_string(vk - static_cast<uint32_t>(VK_NUMPAD0));
    } else {
        switch (vk) {
            case VK_SPACE: out += "Space"; break;
            case VK_RETURN: out += "Enter"; break;
            case VK_LEFT: out += "Left"; break;
            case VK_RIGHT: out += "Right"; break;
            case VK_UP: out += "Up"; break;
            case VK_DOWN: out += "Down"; break;
            case VK_HOME: out += "Home"; break;
            case VK_END: out += "End"; break;
            case VK_PRIOR: out += "PageUp"; break;
            case VK_NEXT: out += "PageDown"; break;
            case VK_INSERT: out += "Insert"; break;
            case VK_DELETE: out += "Delete"; break;
            case VK_ADD: out += "NumPadAdd"; break;
            case VK_SUBTRACT: out += "NumPadSubtract"; break;
            case VK_MULTIPLY: out += "NumPadMultiply"; break;
            case VK_DIVIDE: out += "NumPadDivide"; break;
            case VK_DECIMAL: out += "NumPadDecimal"; break;
            default: {
                char buf[16];
                std::snprintf(buf, sizeof(buf), "0x%02X", static_cast<unsigned>(vk & 0xFFu));
                out += buf;
                break;
            }
        }
    }
    return out;
}

bool parse_hotkey_spec(const std::string& spec, uint32_t& out_vk, bool& out_require_ctrl) {
    HotkeyBinding b{};
    if (!parse_hotkey_binding(spec, b) || !b.bound() || b.alt || b.shift) {
        return false;
    }
    out_vk = b.vk;
    out_require_ctrl = b.ctrl;
    return true;
}

std::string format_hotkey_spec(uint32_t vk, bool require_ctrl) {
    return format_hotkey_binding(HotkeyBinding{vk, require_ctrl, false, false});
}

// ---------------------------------------------------------------------------
// emote.json parsing & addons directory scanning
// ---------------------------------------------------------------------------

bool parse_emote_json_file(const std::wstring& json_path, const std::wstring& addon_dir, EmoteAddon& out) {
    std::string raw;
    if (!read_file_bytes(json_path, raw)) {
        return false;
    }

    JsonValue root_val;
    JsonParser parser(raw);
    if (!parser.parse(root_val) || !root_val.is_object()) {
        return false;
    }

    const JsonObject& root = root_val.as_object();

    if (const JsonValue* schema_v = find_key(root, "schema")) {
        if (!schema_v->is_number() || static_cast<int>(schema_v->as_number()) != 1) {
            return false;
        }
    }

    const JsonValue* id_v = find_key(root, "id");
    if (!id_v || !id_v->is_string() || !is_safe_addon_id(id_v->as_string())) {
        return false;
    }

    const JsonValue* files_v = find_key(root, "files");
    if (!files_v || !files_v->is_object()) {
        return false;
    }
    const JsonObject& files = files_v->as_object();

    EmoteAddon addon{};
    addon.id = id_v->as_string();
    addon.addon_dir = addon_dir;

    if (const JsonValue* v = find_key(root, "version"); v && v->is_string() && !v->as_string().empty()) {
        addon.version = v->as_string();
    }
    if (const JsonValue* v = find_key(root, "author"); v && v->is_string()) {
        addon.author = v->as_string();
    }
    if (const JsonValue* titles_v = find_key(root, "titles"); titles_v && titles_v->is_object()) {
        const JsonObject& t = titles_v->as_object();
        if (const JsonValue* s = find_key(t, "zh-CN"); s && s->is_string()) addon.titles.zh_cn = s->as_string();
        if (const JsonValue* s = find_key(t, "zh-TW"); s && s->is_string()) addon.titles.zh_tw = s->as_string();
        if (const JsonValue* s = find_key(t, "en");    s && s->is_string()) addon.titles.en = s->as_string();
        if (const JsonValue* s = find_key(t, "ja");    s && s->is_string()) addon.titles.ja = s->as_string();
    }

    if (const JsonValue* v = find_key(root, "intro_s"); v && v->is_number()) {
        addon.intro_s = std::max(0.0f, static_cast<float>(v->as_number()));
    }
    if (const JsonValue* v = find_key(root, "loop_s"); v && v->is_number()) {
        addon.loop_s = std::max(0.0f, static_cast<float>(v->as_number()));
    }
    if (const JsonValue* v = find_key(root, "loops"); v && v->is_bool()) {
        addon.loops = v->as_bool();
    }
    if (const JsonValue* v = find_key(root, "walk"); v && v->is_bool()) {
        addon.walk = v->as_bool();
    }
    if (const JsonValue* v = find_key(root, "move_speed"); v && v->is_number()) {
        addon.move_speed = std::max(0.0f, static_cast<float>(v->as_number()));
    }
    if (const JsonValue* v = find_key(root, "forward_only"); v && v->is_bool()) {
        addon.forward_only = v->as_bool();
    }
    if (const JsonValue* v = find_key(root, "default_slot"); v && v->is_number()) {
        const int ds = static_cast<int>(v->as_number());
        addon.default_slot = (ds >= 1 && ds <= kSlotCount) ? ds : 0;
    }

    // Required file: stand
    const JsonValue* stand_v = find_key(files, "stand");
    if (!stand_v || !stand_v->is_string() || stand_v->as_string().empty()) {
        return false;
    }
    if (!is_safe_relative_asset_path(stand_v->as_string())) {
        return false;
    }
    const std::wstring stand_abs = join_addon_path(addon_dir, stand_v->as_string());
    if (!file_exists_regular(stand_abs)) {
        return false;
    }
    addon.stand_clip_path = stand_abs;

    // Optional files: reject unsafe paths; populate only if non-empty and existing on disk
    auto resolve_optional = [&](const char* key, std::wstring& dst) -> bool {
        const JsonValue* fv = find_key(files, key);
        if (!fv || fv->is_null()) {
            return true;
        }
        if (!fv->is_string()) {
            return false;
        }
        const std::string& rel = fv->as_string();
        if (rel.empty()) {
            return true;
        }
        if (!is_safe_relative_asset_path(rel)) {
            return false;
        }
        const std::wstring abs_path = join_addon_path(addon_dir, rel);
        if (file_exists_regular(abs_path)) {
            dst = abs_path;
        }
        return true;
    };

    if (!resolve_optional("move", addon.move_clip_path)) return false;
    if (!resolve_optional("intro_audio", addon.intro_wav_path)) return false;
    if (!resolve_optional("loop_audio", addon.loop_wav_path)) return false;
    if (!resolve_optional("icon", addon.icon_path)) return false;

    out = std::move(addon);
    return true;
}

std::vector<EmoteAddon> scan_addons(const std::wstring& addons_root) {
    std::vector<EmoteAddon> addons;
    if (addons_root.empty()) {
        return addons;
    }

    std::wstring search_pattern = addons_root;
    if (search_pattern.back() != L'\\' && search_pattern.back() != L'/') {
        search_pattern.push_back(L'\\');
    }
    const std::wstring base_dir = search_pattern;
    search_pattern += L'*';

    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(search_pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return addons;
    }

    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            continue;
        }
        if (std::wcscmp(fd.cFileName, L".") == 0 || std::wcscmp(fd.cFileName, L"..") == 0) {
            continue;
        }
        const std::wstring subdir = base_dir + fd.cFileName;
        const std::wstring json_path = subdir + L"\\emote.json";
        if (!file_exists_regular(json_path)) {
            continue;
        }
        EmoteAddon addon;
        if (parse_emote_json_file(json_path, subdir, addon)) {
            addons.push_back(std::move(addon));
        }
    } while (FindNextFileW(hFind, &fd) != 0);

    FindClose(hFind);

    std::sort(addons.begin(), addons.end(), [](const EmoteAddon& a, const EmoteAddon& b) {
        const int sa = (a.default_slot == 0) ? 99 : a.default_slot;
        const int sb = (b.default_slot == 0) ? 99 : b.default_slot;
        if (sa != sb) {
            return sa < sb;
        }
        return a.id < b.id;
    });

    // Deduplicate by id, preserving deterministic order
    std::unordered_set<std::string> seen;
    std::vector<EmoteAddon> unique_addons;
    unique_addons.reserve(addons.size());
    for (auto& addon : addons) {
        if (seen.insert(addon.id).second) {
            unique_addons.push_back(std::move(addon));
        }
    }
    return unique_addons;
}

// ---------------------------------------------------------------------------
// config.ini load & write
// ---------------------------------------------------------------------------

bool load_config_ini(const std::wstring& ini_path, DanceConfig& cfg) {
    cfg = DanceConfig{};

    std::string raw;
    if (!read_file_bytes(ini_path, raw)) {
        // Missing file returns defaults (does not fail)
        return true;
    }

    size_t pos = 0;
    if (raw.size() >= 3 &&
        static_cast<unsigned char>(raw[0]) == 0xEF &&
        static_cast<unsigned char>(raw[1]) == 0xBB &&
        static_cast<unsigned char>(raw[2]) == 0xBF) {
        pos = 3;
    }

    std::string section;
    while (pos < raw.size()) {
        size_t nl = raw.find('\n', pos);
        if (nl == std::string::npos) {
            nl = raw.size();
        }
        std::string line = raw.substr(pos, nl - pos);
        pos = (nl < raw.size()) ? (nl + 1) : raw.size();

        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        line = trim_ascii(line);
        if (line.empty() || line[0] == ';' || line[0] == '#') {
            continue;
        }

        if (line.front() == '[' && line.back() == ']') {
            section = to_lower_ascii(trim_ascii(line.substr(1, line.size() - 2)));
            continue;
        }

        const size_t eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }

        const std::string key = to_lower_ascii(trim_ascii(line.substr(0, eq)));
        const std::string val = trim_ascii(line.substr(eq + 1));

        if (section == "slots") {
            if (key.size() == 5 && key.compare(0, 4, "slot") == 0 &&
                key[4] >= '1' && key[4] <= '8') {
                const int idx = key[4] - '1';
                cfg.slots[static_cast<size_t>(idx)] = val;
            }
        } else if (section == "hotkeys") {
            if (key == "npc_toggle" || key == "npc_toggle_key") {
                HotkeyBinding parsed{};
                if (parse_hotkey_binding(val, parsed)) {
                    cfg.npc_toggle_key = parsed;
                }
            } else if (key.size() == 9 && key.compare(0, 4, "slot") == 0 &&
                       key[4] >= '1' && key[4] <= '8' && key.compare(5, 4, "_key") == 0) {
                const int idx = key[4] - '1';
                HotkeyBinding parsed{};
                if (parse_hotkey_binding(val, parsed)) {
                    cfg.slot_keys[static_cast<size_t>(idx)] = parsed;
                }
            }
        } else if (section == "party") {
            if (key == "npc_dance_default") {
                bool b = false;
                if (parse_bool_ini(val, b)) cfg.npc_dance_default = b;
            } else if (key == "npc_radius") {
                float f = 0.0f;
                if (parse_float_ini(val, f)) cfg.npc_radius = std::clamp(f, 5.0f, 500.0f);
            } else if (key == "npc_max") {
                int n = 0;
                if (parse_int_ini(val, n)) cfg.npc_max = std::clamp(n, 1, 256);
            }
        } else if (section == "audio") {
            if (key == "music_enabled") {
                bool b = false;
                if (parse_bool_ini(val, b)) cfg.music_enabled = b;
            } else if (key == "music_volume") {
                float f = 0.0f;
                if (parse_float_ini(val, f)) cfg.music_volume = std::clamp(f, 0.0f, 2.0f);
            } else if (key == "feedback_beep") {
                bool b = false;
                if (parse_bool_ini(val, b)) cfg.feedback_beep = b;
            }
        } else if (section == "gameplay") {
            if (key == "allow_in_cutscene") {
                bool b = false;
                if (parse_bool_ini(val, b)) cfg.allow_in_cutscene = b;
            } else if (key == "allow_move_while_dancing") {
                bool b = false;
                if (parse_bool_ini(val, b)) cfg.allow_move_while_dancing = b;
            } else if (key == "allow_walk_switch") {
                bool b = false;
                if (parse_bool_ini(val, b)) cfg.allow_walk_switch = b;
            } else if (key == "limit_move_speed") {
                bool b = false;
                if (parse_bool_ini(val, b)) cfg.limit_move_speed = b;
            } else if (key == "lock_rotation") {
                bool b = false;
                if (parse_bool_ini(val, b)) cfg.lock_rotation = b;
            }
        }
    }

    return true;
}

bool write_default_config_ini(const std::wstring& ini_path, const DanceConfig& cfg) {
    if (ini_path.empty()) {
        return false;
    }

    std::error_code ec;
    const std::filesystem::path p(ini_path);
    const std::filesystem::path parent = p.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
    }

    FILE* f = _wfopen(ini_path.c_str(), L"wb");
    if (!f) {
        return false;
    }

    const float npc_radius = std::clamp(cfg.npc_radius, 5.0f, 500.0f);
    const int npc_max = std::clamp(cfg.npc_max, 1, 256);
    const float music_volume = std::clamp(cfg.music_volume, 0.0f, 2.0f);
    const std::string npc_hotkey = format_hotkey_binding(cfg.npc_toggle_key);

    std::fprintf(f, "# VI-GangnamStyle Dance Pack Configuration\n\n");
    std::fprintf(f, "[slots]\n");
    for (int i = 0; i < kSlotCount; ++i) {
        std::fprintf(f, "slot%d=%s\n", i + 1, cfg.slots[static_cast<size_t>(i)].c_str());
    }

    std::fprintf(f, "\n[hotkeys]\n");
    for (int i = 0; i < kSlotCount; ++i) {
        const std::string key_str = format_hotkey_binding(cfg.slot_keys[static_cast<size_t>(i)]);
        std::fprintf(f, "slot%d_key=%s\n", i + 1, key_str.c_str());
    }
    std::fprintf(f, "npc_toggle=%s\n", npc_hotkey.c_str());

    std::fprintf(f, "\n[party]\n");
    std::fprintf(f, "npc_dance_default=%s\n", cfg.npc_dance_default ? "true" : "false");
    if (std::fabs(npc_radius - std::round(npc_radius)) < 1e-4f) {
        std::fprintf(f, "npc_radius=%.0f\n", static_cast<double>(std::round(npc_radius)));
    } else {
        std::fprintf(f, "npc_radius=%.2f\n", static_cast<double>(npc_radius));
    }
    std::fprintf(f, "npc_max=%d\n", npc_max);

    std::fprintf(f, "\n[audio]\n");
    std::fprintf(f, "music_enabled=%s\n", cfg.music_enabled ? "true" : "false");
    std::fprintf(f, "music_volume=%.3f\n", static_cast<double>(music_volume));
    std::fprintf(f, "feedback_beep=%s\n", cfg.feedback_beep ? "true" : "false");

    std::fprintf(f, "\n[gameplay]\n");
    std::fprintf(f, "allow_in_cutscene=%s\n", cfg.allow_in_cutscene ? "true" : "false");
    std::fprintf(f, "allow_move_while_dancing=%s\n", cfg.allow_move_while_dancing ? "true" : "false");
    std::fprintf(f, "allow_walk_switch=%s\n", cfg.allow_walk_switch ? "true" : "false");
    std::fprintf(f, "limit_move_speed=%s\n", cfg.limit_move_speed ? "true" : "false");
    std::fprintf(f, "lock_rotation=%s\n", cfg.lock_rotation ? "true" : "false");

    const bool ok = (std::ferror(f) == 0);
    std::fclose(f);
    return ok;
}

// ---------------------------------------------------------------------------
// Slot binding resolution
// ---------------------------------------------------------------------------

ResolvedSlots bind_addons_to_slots(const DanceConfig& cfg, const std::vector<EmoteAddon>& addons) {
    ResolvedSlots res{};
    res.slot_addons.fill(nullptr);

    for (const EmoteAddon& addon : addons) {
        if (addon.valid()) {
            res.by_id[addon.id] = &addon;
        }
    }

    std::unordered_set<std::string> assigned_ids;

    // 1. Honor explicit cfg.slots[i] if addon exists
    for (int i = 0; i < kSlotCount; ++i) {
        const std::string& wanted_id = cfg.slots[static_cast<size_t>(i)];
        if (wanted_id.empty()) {
            continue;
        }
        const auto it = res.by_id.find(wanted_id);
        if (it != res.by_id.end()) {
            res.slot_addons[static_cast<size_t>(i)] = it->second;
            assigned_ids.insert(it->second->id);
        }
    }

    // 2. Auto-assign remaining addons into their requested default_slot (1..8) if free
    for (const EmoteAddon& addon : addons) {
        if (!addon.valid() || assigned_ids.count(addon.id) != 0) {
            continue;
        }
        if (addon.default_slot >= 1 && addon.default_slot <= kSlotCount) {
            const size_t idx = static_cast<size_t>(addon.default_slot - 1);
            if (res.slot_addons[idx] == nullptr) {
                res.slot_addons[idx] = &addon;
                assigned_ids.insert(addon.id);
            }
        }
    }

    // 3. Fill remaining empty slots with any remaining unassigned addons
    for (const EmoteAddon& addon : addons) {
        if (!addon.valid() || assigned_ids.count(addon.id) != 0) {
            continue;
        }
        for (int i = 0; i < kSlotCount; ++i) {
            if (res.slot_addons[static_cast<size_t>(i)] == nullptr) {
                res.slot_addons[static_cast<size_t>(i)] = &addon;
                assigned_ids.insert(addon.id);
                break;
            }
        }
    }

    return res;
}

} // namespace vidance
