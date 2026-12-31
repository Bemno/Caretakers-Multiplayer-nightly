// Personal details out of the logs before a bug report leaves the computer. The same rules, in
// the same order, as scrub() in coopnet/report.py, as plain searches: std::regex takes minutes
// and can overflow the stack on a 3 MB log.
#pragma once

#include "net_util.hpp"

namespace coopsync::net::scrubbing
{
    inline bool slash(char c) { return c == '\\' || c == '/'; }
    inline bool digit(char c) { return c >= '0' && c <= '9'; }
    inline bool letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
    // Length of the blank at s[i], 0 when there is none: Python's \s for text.
    inline size_t blank(std::string_view s, size_t i)
    {
        const auto at = [&](size_t k) { return i + k < s.size() ? static_cast<unsigned char>(s[i + k]) : 0u; };
        const unsigned a = at(0), b = at(1), c = at(2);
        if (a == ' ' || (a >= 0x09 && a <= 0x0D) || (a >= 0x1C && a <= 0x1F)) return 1;
        if (a == 0xC2 && (b == 0x85 || b == 0xA0)) return 2;
        if (a == 0xE1 && b == 0x9A && c == 0x80) return 3;
        if (a == 0xE2 && b == 0x80 && ((c >= 0x80 && c <= 0x8A) || c == 0xA8 || c == 0xA9 || c == 0xAF)) return 3;
        if (a == 0xE2 && b == 0x81 && c == 0x9F) return 3;
        if (a == 0xE3 && b == 0x80 && c == 0x80) return 3;
        return 0;
    }
    inline size_t slashes(std::string_view s, size_t i) { while (i < s.size() && slash(s[i])) ++i; return i; }
    inline bool word(std::string_view s, size_t i, std::string_view w)
    {
        if (i + w.size() > s.size()) return false;
        for (size_t k = 0; k < w.size(); ++k) if ((letter(s[i + k]) ? s[i + k] | 0x20 : s[i + k]) != w[k]) return false;
        return true;
    }
    // "<slashes>name<slashes>one part" from i: where it ends, 0 when it is not there.
    inline size_t folder(std::string_view s, size_t i, std::string_view name)
    {
        size_t at = slashes(s, i);
        if (at == i || !word(s, at, name)) return 0;
        const size_t from = slashes(s, at + name.size());
        if (from == at + name.size()) return 0;
        size_t end = from;
        while (end < s.size() && !std::strchr("\\/\"'<>|", s[end] ? s[end] : 'x') && !blank(s, end)) ++end;
        return end > from ? end : 0;
    }
    inline size_t user_at(std::string_view s, size_t i) { return letter(s[i]) && i + 1 < s.size() && s[i + 1] == ':' ? folder(s, i + 2, "users") : 0; }
    inline size_t home_at(std::string_view s, size_t i)
    {
        const auto path = [&](size_t from) -> size_t {
            const size_t a = slashes(s, from);
            if (a == from) return 0;
            if (word(s, a, "var") && slashes(s, a + 3) > a + 3) if (const auto end = folder(s, a + 3, "home")) return end;
            return folder(s, from, "home");
        };
        if (letter(s[i]) && i + 1 < s.size() && s[i + 1] == ':') return path(i + 2);
        return slash(s[i]) ? path(i) : 0;
    }
    inline size_t steam_at(std::string_view s, size_t i) { return s.substr(i, 7) == "7656119" && i + 17 <= s.size() && digits(s.substr(i + 7, 10)) ? i + 17 : 0; }
    inline size_t ip_at(std::string_view s, size_t i)
    {
        if (!digit(s[i]) || (i && (digit(s[i - 1]) || s[i - 1] == '.'))) return 0;
        if (s.substr(i, 7) == "0.0.0.0" || s.substr(i, 4) == "127.") return 0;
        for (int part = 0; part < 4; ++part)
        {
            size_t n = 0;
            while (n < 3 && i + n < s.size() && digit(s[i + n])) ++n;
            if (!n) return 0;
            i += n;
            if (part < 3 && (i >= s.size() || s[i++] != '.')) return 0;
        }
        return i < s.size() && (digit(s[i]) || s[i] == '.') ? 0 : i;
    }
    // find(s, i) gives the end of a match at i or 0; put(match) what stands there instead.
    template <class F, class G> std::string each(const std::string& s, F&& find, G&& put)
    {
        std::string out;
        out.reserve(s.size());
        for (size_t i = 0; i < s.size();)
        {
            if (const size_t end = find(std::string_view{s}, i)) { out += put(std::string_view{s}.substr(i, end - i)); i = end; }
            else out += s[i++];
        }
        return out;
    }
    inline size_t length(std::string_view s) { return static_cast<size_t>(std::count_if(s.begin(), s.end(), [](char c) { return (c & 0xC0) != 0x80; })); }
} // namespace coopsync::net::scrubbing

namespace coopsync::net
{
    // text is valid UTF-8 (clean_utf8).
    inline std::string scrub(std::string text, const Lines& names)
    {
        using namespace scrubbing;
        text = each(text, user_at, [](auto) { return "<user>"; });
        text = each(text, home_at, [](auto) { return "<home>"; });
        text = each(text, steam_at, [](auto id) { return "sid-" + sha256(id).substr(0, 8); });
        for (const std::string tag : {"MachineId", "LoginId", "EpicAccountId", "UserName"})
        {
            const auto open = "<" + tag + ">", close = "</" + tag + ">";
            for (size_t at = 0; (at = text.find(open, at)) != std::string::npos; at += open.size())
            {
                const auto end = text.find('<', at + open.size());
                if (end != std::string::npos && text.compare(end, close.size(), close) == 0) text.erase(at + open.size(), end - at - open.size());
            }
        }
        text = each(text, ip_at, [](auto) { return "<ip>"; });
        for (size_t i = 0; i < names.size(); ++i) if (length(names[i]) >= 3) text = replaced(std::move(text), names[i], "<player" + std::to_string(i + 1) + ">");
        return text;
    }
} // namespace coopsync::net
