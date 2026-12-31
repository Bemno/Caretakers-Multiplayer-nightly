// Files over the line link, in base64 chunks that each fit a datagram. Port of
// coopnet/transfer.py and Outgoing in coopnet.py.
#pragma once

#include <unordered_map>

#include "net_util.hpp"

namespace coopsync::net
{
    constexpr size_t RAW_CHUNK = 900, IN_FLIGHT = 128;
    constexpr double RESEND_AFTER = 1.0;

    struct Chunk { std::string tid; size_t i, n; std::string digest, name; std::string_view data; };
    inline std::optional<Chunk> parse_chunk(std::string_view line)
    {
        std::string_view p[7];
        for (int k = 0; k < 6; ++k)
        {
            const auto at = line.find('|');
            if (at == std::string_view::npos) return {};
            p[k] = line.substr(0, at);
            line.remove_prefix(at + 1);
        }
        if (p[0] != "file") return {};
        return Chunk{std::string{p[1]}, number<size_t>(p[2]), number<size_t>(p[3]), std::string{p[4]}, clean_utf8(p[5]), line};
    }

    class Outgoing
    {
        std::vector<std::string> m_lines;
        std::vector<double> m_sent;
        std::deque<size_t> m_queue; // still to send or confirm, rotated instead of rescanned
        std::unordered_map<size_t, double> m_flying;
        size_t m_acked = 0;

      public:
        std::string name, tid;
        size_t window = IN_FLIGHT;

        Outgoing(const std::string& data, const std::string& as) : name(as), tid(random_hex(8))
        {
            const auto digest = sha1(data);
            const auto safe = U(P(replaced(as, "\\", "/")).filename());
            const size_t n = std::max<size_t>(1, (data.size() + RAW_CHUNK - 1) / RAW_CHUNK);
            for (size_t i = 0; i < n; ++i)
            {
                m_lines.push_back("file|" + tid + "|" + std::to_string(i) + "|" + std::to_string(n) + "|" + digest + "|" + safe + "|"
                                  + base64(std::string_view{data}.substr(std::min(i * RAW_CHUNK, data.size()), RAW_CHUNK)));
                m_queue.push_back(i);
            }
            m_sent.assign(n, -1e9);
        }
        // Calls send(line) for the chunks due now, looking at `limit` at most; returns how many went.
        template <class F> size_t pump(double now, size_t limit, F&& send)
        {
            size_t out = 0;
            std::erase_if(m_flying, [&](const auto& f) { return now - f.second >= RESEND_AFTER; });
            for (size_t looks = 0, most = std::min(limit, m_queue.size()); !m_queue.empty() && looks < most && m_flying.size() < window; ++looks)
            {
                const size_t i = m_queue.front();
                m_queue.pop_front();
                if (m_lines[i].empty()) continue;
                m_queue.push_back(i);
                if (now - m_sent[i] < RESEND_AFTER) continue;
                send(m_lines[i]);
                m_sent[i] = m_flying[i] = now;
                ++out;
            }
            return out;
        }
        void ack(size_t i)
        {
            m_flying.erase(i);
            if (i >= m_lines.size() || m_lines[i].empty()) return;
            m_lines[i] = {};
            ++m_acked;
        }
        bool done() const { return m_acked >= m_lines.size(); }
    };

    class Receiver
    {
        static constexpr size_t MOST = 8; // transfers at once: a sender that began others has given up the oldest
        struct Entry { size_t n = 0; std::string digest, name; std::map<size_t, std::string> parts; uint64_t used = 0; };
        fs::path m_dir;
        std::map<std::string, Entry> m_pending;
        uint64_t m_feeds = 0;

      public:
        explicit Receiver(fs::path dir) : m_dir(std::move(dir)) {}
        void clear() { m_pending.clear(); }
        // The finished file, once every chunk is in and the whole matches its hash.
        std::optional<fs::path> feed(const Chunk& c)
        {
            if (!c.n || c.n > (1u << 21) || c.i >= c.n) throw std::invalid_argument("bad chunk");
            auto part = unbase64(c.data);
            if (!m_pending.contains(c.tid) && m_pending.size() >= MOST)
                m_pending.erase(std::min_element(m_pending.begin(), m_pending.end(), [](const auto& a, const auto& b) { return a.second.used < b.second.used; }));
            auto& e = m_pending[c.tid];
            if (!e.n) { e.n = c.n; e.digest = c.digest; e.name = c.name; }
            if (c.i >= e.n) throw std::invalid_argument("bad chunk");
            e.used = ++m_feeds;
            e.parts[c.i] = std::move(part);
            if (e.parts.size() < e.n) return {};
            Entry whole = std::move(e);
            m_pending.erase(c.tid);
            std::string data;
            for (const auto& [i, p] : whole.parts) data += p;
            if (sha1(data) != whole.digest) return {};
            const auto name = P(replaced(whole.name, "\\", "/")).filename();
            // A name from the network: a file in the folder, never a drive, a stream or the folder itself.
            if (name.empty() || name == L"." || name == L".." || name.native().find(L':') != std::wstring::npos) throw std::invalid_argument("bad file name");
            make_dirs(m_dir);
            write_whole(m_dir / name, data);
            return m_dir / name;
        }
        std::optional<std::pair<size_t, size_t>> progress(const std::string& tid) const
        {
            const auto e = m_pending.find(tid);
            if (e == m_pending.end()) return {};
            return std::pair{e->second.parts.size(), e->second.n};
        }
    };
} // namespace coopsync::net
