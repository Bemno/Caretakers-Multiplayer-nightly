// A way to the other player: UDP to a fixed address (test bench), nothing (no Steam);
// net_lan.hpp and net_steam.hpp hold the others. Port of the links in coopnet.py.
#pragma once

#include "net_util.hpp"

namespace coopsync::net
{
    using Mail = std::vector<std::pair<std::string, std::string>>; // (id, data)

    struct Link
    {
        std::string my_id;
        virtual ~Link() = default;
        virtual const char* kind() const = 0;
        virtual void send(std::string_view data, bool reliable = true) = 0;
        virtual Lines receive() = 0;
        virtual void send_q(const std::string&, std::string_view) {}
        virtual Mail receive_q() { return {}; }
        virtual void tick() {}
        virtual std::optional<std::string> peer_id() { return {}; }
        virtual Lines hello_lines() { return {}; }
        virtual Lines take_events() { return {}; }
        virtual void clear_peer() {}
    };

    // Never cleaned up: that would run while the process ends.
    inline void winsock() { static const int up = [] { WSADATA d; return WSAStartup(MAKEWORD(2, 2), &d); }(); (void)up; }

    struct Addr
    {
        sockaddr_in a{};
        std::string ip() const { char t[INET_ADDRSTRLEN]; return inet_ntop(AF_INET, &a.sin_addr, t, sizeof(t)) ? t : ""; }
        int port() const { return ntohs(a.sin_port); }
        std::string text() const { return ip() + ":" + std::to_string(port()); }
        bool operator==(const Addr& o) const { return a.sin_addr.s_addr == o.a.sin_addr.s_addr && a.sin_port == o.a.sin_port; }
    };
    inline Addr address(const std::string& host, int port)
    {
        winsock();
        addrinfo hint{}, *found = nullptr;
        hint.ai_family = AF_INET;
        hint.ai_socktype = SOCK_DGRAM;
        if (GetAddrInfoA(host.c_str(), nullptr, &hint, &found) || !found) throw std::runtime_error("no address for " + host);
        Addr out;
        out.a = *reinterpret_cast<sockaddr_in*>(found->ai_addr);
        out.a.sin_port = htons(static_cast<u_short>(port));
        FreeAddrInfoA(found);
        return out;
    }

    class Udp
    {
        SOCKET m_s = INVALID_SOCKET;

      public:
        Udp() = default;
        ~Udp() { close(); }
        Udp(const Udp&) = delete;
        Udp& operator=(const Udp&) = delete;
        explicit operator bool() const { return m_s != INVALID_SOCKET; }
        void close() { if (m_s != INVALID_SOCKET) closesocket(m_s); m_s = INVALID_SOCKET; }
        // False when the port is taken.
        bool open(int port, bool shared = false)
        {
            winsock();
            close();
            m_s = socket(AF_INET, SOCK_DGRAM, 0);
            const BOOL yes = TRUE;
            if (shared) setsockopt(m_s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));
            if (shared) setsockopt(m_s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&yes), sizeof(yes));
            // A burst of file chunks must fit while the thread is busy with the disk.
            const int room = 1 << 20;
            setsockopt(m_s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&room), sizeof(room));
            Addr any;
            any.a.sin_family = AF_INET;
            any.a.sin_port = htons(static_cast<u_short>(port));
            u_long on = 1;
            ioctlsocket(m_s, FIONBIO, &on);
            if (bind(m_s, reinterpret_cast<sockaddr*>(&any.a), sizeof(any.a)) == 0) return true;
            close();
            return false;
        }
        int port() const
        {
            Addr me;
            int n = sizeof(me.a);
            getsockname(m_s, reinterpret_cast<sockaddr*>(&me.a), &n);
            return me.port();
        }
        void send(std::string_view data, const Addr& to)
        {
            if (m_s != INVALID_SOCKET) sendto(m_s, data.data(), static_cast<int>(data.size()), 0, reinterpret_cast<const sockaddr*>(&to.a), sizeof(to.a));
        }
        bool receive(std::string& data, Addr& from)
        {
            thread_local std::string room(65536, '\0');
            while (m_s != INVALID_SOCKET)
            {
                int n = sizeof(from.a);
                const int got = recvfrom(m_s, room.data(), static_cast<int>(room.size()), 0, reinterpret_cast<sockaddr*>(&from.a), &n);
                if (got >= 0) { data.assign(room.data(), static_cast<size_t>(got)); return true; }
                // The other side's closed port comes back as an error here; the next packet may be fine.
                if (WSAGetLastError() != WSAECONNRESET) return false;
            }
            return false;
        }
    };

    // Test bench. Friend-list traffic (channel 1 on Steam) travels as lines starting with q|,
    // addressed udp:<port> on the peer's host.
    class UdpLink final : public Link
    {
        Udp m_sock;
        std::string m_host;
        Addr m_peer;
        Mail m_q;
        double m_loss; // tests only
        uint32_t m_dice;

      public:
        UdpLink(int listen, const std::string& peer, double loss = 0) : m_loss(loss), m_dice(static_cast<uint32_t>(listen) * 2654435761u | 1u)
        {
            const auto at = peer.rfind(':');
            m_host = peer.substr(0, at);
            m_peer = address(m_host, number<int>(peer.substr(at + 1)));
            my_id = "udp:" + std::to_string(listen);
            if (!m_sock.open(listen)) throw std::runtime_error("port taken: " + std::to_string(listen));
        }
        const char* kind() const override { return "udp"; }
        std::optional<std::string> peer_id() override { return "udp:" + std::to_string(m_peer.port()); }
        Lines hello_lines() override { return {"steam|0|me|" + my_id + "|"}; }
        void send(std::string_view data, bool) override
        {
            m_dice ^= m_dice << 13; m_dice ^= m_dice >> 17; m_dice ^= m_dice << 5;
            if (m_loss > 0 && m_dice / 4294967296.0 < m_loss) return;
            m_sock.send(data, m_peer);
        }
        void send_q(const std::string& to, std::string_view data) override
        {
            const auto at = to.find(':');
            if (at == std::string::npos || !digits(to.substr(at + 1))) return;
            Addr a = m_peer;
            a.a.sin_port = htons(number<u_short>(to.substr(at + 1)));
            m_sock.send("q|" + std::string{data}, a);
        }
        Lines receive() override
        {
            Lines out;
            std::string data;
            Addr from;
            while (m_sock.receive(data, from))
            {
                if (data.starts_with("q|")) m_q.emplace_back("udp:" + std::to_string(from.port()), data.substr(2));
                else out.push_back(data);
            }
            return out;
        }
        Mail receive_q() override { return std::exchange(m_q, {}); }
    };

    // Steam could not start: LAN play, saves and bug reports go on; the mod offers LAN only.
    class NoSteamLink final : public Link
    {
        std::string m_reason;

      public:
        explicit NoSteamLink(std::string_view reason) : m_reason(field(reason)) {}
        const char* kind() const override { return "none"; }
        Lines hello_lines() override { return {"steam|0|me||", "steam|0|nosteam|" + m_reason}; }
        void send(std::string_view, bool) override {}
        Lines receive() override { return {}; }
    };
} // namespace coopsync::net
