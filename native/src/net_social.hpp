// Friend-list traffic between players, apart from the game (channel 1), invite codes and
// typed ids. Port of coopnet/social.py and the codes in steam.py.
#pragma once

#include "net_link.hpp"

namespace coopsync::net
{
    // TLC-<base32 of the Steam id>, without padding.
    inline std::string encode_code(uint64_t id)
    {
        static constexpr char A[] = "abcdefghijklmnopqrstuvwxyz234567";
        std::string out = "TLC-";
        for (int bit = 59; bit > -5; bit -= 5) out += A[(bit >= 0 ? id >> bit : id << -bit) & 31];
        return out;
    }
    inline std::optional<uint64_t> decode_code(std::string_view text)
    {
        auto t = lower(strip(text));
        if (!t.starts_with("tlc-") || t.size() != 17) return {};
        uint64_t id = 0;
        for (size_t i = 4; i < 17; ++i)
        {
            const char c = t[i];
            const int d = c >= 'a' && c <= 'z' ? c - 'a' : c >= '2' && c <= '7' ? c - '2' + 26 : -1;
            if (d < 0) return {};
            id = i < 16 ? id << 5 | static_cast<uint64_t>(d) : id << 4 | static_cast<uint64_t>(d >> 1);
        }
        return id;
    }
    inline std::string parse_id(std::string_view text) // "" when it is none
    {
        const auto t = strip(text);
        if ((t.size() == 17 && digits(t)) || (t.starts_with("udp:") && t.size() > 4 && t.size() < 10 && digits(t.substr(4)))) return t;
        auto l = lower(t);
        if (l.ends_with("/")) l.pop_back();
        if (l.size() >= 17 && digits(l.substr(l.size() - 17)) && l.substr(0, l.size() - 17).ends_with("steamcommunity.com/profiles/")) return l.substr(l.size() - 17);
        const auto id = decode_code(t);
        return id ? std::to_string(*id) : "";
    }

    class Social
    {
        std::string m_mode = "menu", m_world, m_version;
        std::set<std::string> m_approved;

      public:
        // Returns (packets, lines for Lua).
        std::pair<Mail, Lines> command(const Lines& a)
        {
            const auto& cmd = a[0];
            Mail mail;
            if (cmd == "approved")
            {
                m_approved.clear();
                for (auto& i : split(arg(a, 1), ',')) if (!i.empty()) m_approved.insert(i);
            }
            else if (cmd == "state")
            {
                m_mode = arg(a, 1).empty() ? "menu" : a[1];
                m_world = arg(a, 2);
                if (!arg(a, 3).empty()) m_version = a[3];
            }
            else if (cmd == "ask") { for (auto& i : split(arg(a, 1), ',')) if (!i.empty()) mail.emplace_back(i, "who"); }
            else if (cmd == "qsend" && a.size() >= 3) mail.emplace_back(a[1], join({a.begin() + 2, a.end()}, "|"));
            return {mail, {}};
        }
        std::pair<Mail, Lines> incoming(const std::string& from, std::string_view data, const std::optional<std::string>& peer) const
        {
            const auto p = split(clean_utf8(data), '|');
            if (p[0] == "who")
            {
                if (!m_approved.contains(from)) return {};
                const auto mode = m_mode == "host" && peer && *peer != from ? "full" : m_mode;
                return {{{from, "state|" + mode + "|" + field(m_world) + "|" + field(m_version)}}, {}};
            }
            if (p[0] == "state")
            {
                if (!m_approved.contains(from)) return {};
                return {{}, {"steam|0|friendstate|" + from + "|" + field(arg(p, 1)) + "|" + field(arg(p, 2)) + "|" + field(arg(p, 3))}};
            }
            if (p[0] == "req") return {{}, {"steam|0|request|" + from + "|" + field(arg(p, 1))}};
            if (p[0] == "ok") return {{}, {"steam|0|accepted|" + from}};
            if (p[0] == "no") return {{}, {"steam|0|declined|" + from}};
            if (p[0] == "bye") return {{}, {"steam|0|removed|" + from}};
            return {};
        }
    };
} // namespace coopsync::net
