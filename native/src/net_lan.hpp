// Game traffic over UDP on the local network, hosts found by broadcast. Port of coopnet/lan.py,
// which says how it works; the packets are the same.
#pragma once

#include "net_link.hpp"

namespace coopsync::net
{
    constexpr int LAN_GAME_PORT = 47020, LAN_ANNOUNCE_PORT = 47021;
    constexpr double LAN_ANNOUNCE_EVERY = 2.0, PEER_QUIET = 10.0;

    class LanLink final : public Link
    {
        int m_game_port;
        Addr m_announce_to;
        Udp m_sock, m_disc;
        std::optional<Addr> m_peer;
        double m_heard = 0, m_announced = 0;
        bool m_hosting = false;
        std::string m_world, m_name, m_version;
        Lines m_events;

        void bind(int port)
        {
            if (m_sock) return;
            // A second copy on the same machine takes the next free port.
            for (int i = 0; i < (port ? 10 : 1); ++i) if (m_sock.open(port ? port + i : 0)) return;
        }

      public:
        explicit LanLink(int game_port = LAN_GAME_PORT, int listen_port = LAN_ANNOUNCE_PORT, const std::string& to = "255.255.255.255", int to_port = LAN_ANNOUNCE_PORT)
            : m_game_port(game_port), m_announce_to(address(to, to_port))
        {
            if (!m_disc.open(listen_port, true)) throw std::runtime_error("announce port taken");
        }
        const char* kind() const override { return "lan"; }
        void host(const std::string& world, const std::string& name, const std::string& version)
        {
            bind(m_game_port);
            m_peer.reset();
            m_hosting = true;
            m_world = field(world); m_name = field(name); m_version = field(version);
            m_announced = 0;
        }
        void join(const std::string& addr)
        {
            const auto at = addr.rfind(':');
            const int port = number<int>(at == std::string::npos ? "" : addr.substr(at + 1));
            // A name (Tailscale's MagicDNS) is resolved once: the host's packets are matched on its address.
            Addr to;
            try { to = address(addr.substr(0, at), port); }
            catch (const std::runtime_error&) { m_events.push_back("steam|0|joinfail|" + field(addr)); return; }
            bind(0);
            m_hosting = false;
            m_peer = to;
        }
        void leave() { m_hosting = false; m_peer.reset(); m_sock.close(); }
        std::optional<std::string> peer_id() override { return m_peer ? std::optional{"lan:" + m_peer->text()} : std::nullopt; }
        void send(std::string_view data, bool) override { if (m_peer) m_sock.send(data, *m_peer); }
        Lines receive() override
        {
            Lines out;
            std::string data;
            Addr from;
            while (m_sock.receive(data, from))
            {
                const double now = monotonic();
                const bool hello = m_hosting && data.starts_with("hello|");
                if (hello && !(m_peer && from == *m_peer) && (!m_peer || now - m_heard > PEER_QUIET))
                {
                    m_peer = from;
                    m_events.push_back("steam|0|peer|lan:" + from.text());
                }
                if (m_peer && from == *m_peer) { m_heard = now; out.push_back(data); }
                else if (hello) m_sock.send("full|0", from);
            }
            return out;
        }
        void tick() override
        {
            const double now = monotonic();
            if (m_hosting && m_sock && now - m_announced >= LAN_ANNOUNCE_EVERY)
            {
                m_announced = now;
                m_disc.send("TLCLAN|" + m_world + "|" + m_name + "|" + m_version + "|" + std::to_string(m_sock.port()), m_announce_to);
            }
            std::string data;
            Addr from;
            while (m_disc.receive(data, from))
            {
                if (!data.starts_with("TLCLAN|")) continue;
                const auto p = split(clean_utf8(data).substr(7), '|');
                if (p.size() != 4 || !digits(p[3])) continue;
                m_events.push_back("steam|0|lanserver|" + from.ip() + ":" + p[3] + "|" + field(p[0]) + "|" + field(p[1]) + "|" + field(p[2]));
            }
        }
        Lines take_events() override { return std::exchange(m_events, {}); }
    };

    // This computer's IPv4 addresses, the default route first. The UDP connect sends nothing.
    inline Lines lan_addresses()
    {
        winsock();
        Lines out;
        const auto add = [&](const Addr& a) { const auto t = a.ip(); if (!t.starts_with("0.") && std::find(out.begin(), out.end(), t) == out.end()) out.push_back(t); };
        const SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
        const Addr away = address("192.0.2.1", 9);
        if (connect(s, reinterpret_cast<const sockaddr*>(&away.a), sizeof(away.a)) == 0)
        {
            Addr me;
            int n = sizeof(me.a);
            if (getsockname(s, reinterpret_cast<sockaddr*>(&me.a), &n) == 0) add(me);
        }
        closesocket(s);
        char name[256]{};
        addrinfo hint{}, *found = nullptr;
        hint.ai_family = AF_INET;
        hint.ai_socktype = SOCK_DGRAM;
        if (gethostname(name, sizeof(name)) == 0 && GetAddrInfoA(name, nullptr, &hint, &found) == 0)
        {
            for (auto* i = found; i; i = i->ai_next)
            {
                Addr a;
                a.a = *reinterpret_cast<sockaddr_in*>(i->ai_addr);
                if (!a.ip().starts_with("127.")) add(a);
            }
            FreeAddrInfoA(found);
        }
        return out;
    }
} // namespace coopsync::net
