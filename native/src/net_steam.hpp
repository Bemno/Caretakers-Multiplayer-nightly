// Steam between two players. Port of coopnet/steam.py with one difference: the game has
// started Steam and runs its callbacks (SteamAPI_RunCallbacks), so ours are registered beside
// the game's own and SteamAPI_ManualDispatch must not be used. Verified in the game
// 2026-12-31: the game itself uses neither channel 0 nor 1. Session requests come through
// callback 1251; the config value for them (204) made Steam warn for every message.
#pragma once

#include "net_fault.hpp"
#include "net_social.hpp"

namespace coopsync::net
{
    constexpr int CB_PERSONA_CHANGE = 304, CB_JOIN_REQUESTED = 337, CB_SESSION_REQUEST = 1251;
    constexpr uint64_t APP_ID = 1783560;
    constexpr int SEND_NO_NAGLE = 1, SEND_RELIABLE = 8, SEND_AUTO_RESTART = 32;

    struct SteamIdentity { int type = 16, size = 8; uint64_t id = 0; char rest[120]{}; };
    struct SteamMessage { const char* data; int size; uint32_t conn; SteamIdentity peer; };

    // Laid out as the SDK's CCallbackBase; the virtual functions stand in its order.
    struct SteamCallback
    {
        virtual void Run(void* param) = 0;
        virtual void Run(void* param, bool failed, uint64_t call) = 0;
        virtual int GetCallbackSizeBytes() = 0;
        uint8_t flags = 0;
        int id = 0;
    };
    class SteamHook final : public SteamCallback
    {
        int m_size;
        std::function<void(void*)> m_f;

      public:
        SteamHook(int size, std::function<void(void*)> f) : m_size(size), m_f(std::move(f)) {}
        // On the game's thread, inside the game's own Steam code: nothing may escape.
        void Run(void* p) override { const Guarded g; try { m_f(p); } catch (const std::exception&) {} }
        void Run(void* p, bool, uint64_t) override { Run(p); }
        int GetCallbackSizeBytes() override { return m_size; }
    };

    // The host in a join text, "" when it is something else. Words after the id are for the
    // player to read in Steam's window (AgentKush, PR #31).
    inline std::string join_host(std::string_view text)
    {
        if (!text.starts_with("-coopJoin=")) return "";
        return split(strip(text.substr(10)), ' ')[0];
    }

    // The game shuts Steam down before it ends, while our thread still runs. A call under way
    // then never came back and Steam ended the process itself (exit code 1, 2026-12-31): no
    // DLL_PROCESS_DETACH, so the log's last lines and the save guard's cleaning up were lost.
    // The game's own call to SteamAPI_Shutdown therefore goes through here first.
    inline std::atomic<bool> g_steam_over{false};
    inline std::atomic<int> g_steam_calls{0};
    inline void (*g_steam_shutdown)() = nullptr;
    struct SteamCall // a call may be made while one of these is open
    {
        const bool open;
        SteamCall() : open((++g_steam_calls, !g_steam_over)) {}
        ~SteamCall() { --g_steam_calls; }
        SteamCall(const SteamCall&) = delete;
        SteamCall& operator=(const SteamCall&) = delete;
    };
    inline void steam_shutdown()
    {
        g_steam_over = true;
        for (int i = 0; i < 1000 && g_steam_calls > 0; ++i) Sleep(1);
        g_steam_shutdown();
    }
    // The game's table of functions from steam_api64.dll (a delayed import): one address in it is ours.
    inline bool watch_shutdown(HMODULE steam)
    {
        if (g_steam_shutdown) return true;
        const auto base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
        const auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
        const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];
        const auto real = reinterpret_cast<void (*)()>(GetProcAddress(steam, "SteamAPI_Shutdown"));
        if (!dir.VirtualAddress || !real) return false;
        for (auto d = reinterpret_cast<IMAGE_DELAYLOAD_DESCRIPTOR*>(base + dir.VirtualAddress); d->DllNameRVA; ++d)
        {
            if (_stricmp(reinterpret_cast<const char*>(base + d->DllNameRVA), "steam_api64.dll") != 0) continue;
            const auto names = reinterpret_cast<IMAGE_THUNK_DATA*>(base + d->ImportNameTableRVA);
            const auto slots = reinterpret_cast<void**>(base + d->ImportAddressTableRVA);
            for (size_t i = 0; names[i].u1.AddressOfData; ++i)
            {
                if (IMAGE_SNAP_BY_ORDINAL(names[i].u1.Ordinal)) continue;
                if (std::strcmp(reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names[i].u1.AddressOfData)->Name, "SteamAPI_Shutdown") != 0) continue;
                DWORD was;
                if (!VirtualProtect(&slots[i], sizeof(void*), PAGE_READWRITE, &was)) return false;
                g_steam_shutdown = real;
                InterlockedExchangePointer(&slots[i], reinterpret_cast<void*>(&steam_shutdown));
                VirtualProtect(&slots[i], sizeof(void*), was, &was);
                return true;
            }
        }
        return false;
    }

    class SteamLink final : public Link
    {
        HMODULE m_dll;
        void *m_user{}, *m_friends{}, *m_msgs{}, *m_utils{};
        uint64_t m_me = 0, m_peer = 0;
        double m_heard = 0;
        bool m_pump = false;
        Lines m_events;
        std::set<uint64_t> m_wanted;
        std::mutex m_lock; // m_events and m_wanted: the callbacks run on the game's thread
        std::vector<std::unique_ptr<SteamHook>> m_hooks;

        template <class R, class... A> R call(const char* name, A... a) const
        {
            const auto f = reinterpret_cast<R (*)(A...)>(GetProcAddress(m_dll, name));
            if (!f) throw std::runtime_error(std::string{"steam_api64.dll lacks "} + name);
            const SteamCall now;
            return now.open ? f(a...) : R();
        }
        void event(std::string line) { const std::lock_guard lock{m_lock}; m_events.push_back(std::move(line)); }
        std::string persona(uint64_t id) const
        {
            const char* n = call<const char*>("SteamAPI_ISteamFriends_GetFriendPersonaName", m_friends, id);
            return n ? clean_utf8(n) : "";
        }
        bool online(uint64_t id) const { return call<int>("SteamAPI_ISteamFriends_GetFriendPersonaState", m_friends, id) != 0; }
        void hook(int id, int size, std::function<void(void*)> f)
        {
            m_hooks.push_back(std::make_unique<SteamHook>(size, std::move(f)));
            call<void>("SteamAPI_RegisterCallback", static_cast<SteamCallback*>(m_hooks.back().get()), id);
        }
        // Bound once: they run several hundred times a second.
        int (*m_send)(void*, const SteamIdentity*, const void*, uint32_t, int, int){};
        int (*m_receive)(void*, int, SteamMessage**, int){};
        void (*m_release)(SteamMessage*){};
        void post(uint64_t to, std::string_view data, int flags, int channel) const
        {
            SteamIdentity who;
            who.id = to;
            const SteamCall now;
            if (now.open) m_send(m_msgs, &who, data.data(), static_cast<uint32_t>(data.size()), flags | SEND_AUTO_RESTART, channel);
        }
        template <class F> void drain(int channel, F&& f) const
        {
            SteamMessage* got[64];
            for (int n = 64; n == 64;)
            {
                const SteamCall now;
                n = now.open ? m_receive(m_msgs, channel, got, 64) : 0;
                for (int i = 0; i < n; ++i)
                {
                    std::string data{got[i]->data, static_cast<size_t>(got[i]->size)};
                    const auto from = got[i]->peer.id;
                    m_release(got[i]);
                    f(from, std::move(data));
                }
            }
        }

      public:
        // In the game its own library is found loaded and running. start (netcli): load and start it.
        explicit SteamLink(const fs::path& dll, bool start = false) : m_dll(GetModuleHandleW(L"steam_api64.dll"))
        {
            if (start)
            {
                SetEnvironmentVariableW(L"SteamAppId", std::to_wstring(APP_ID).c_str());
                SetEnvironmentVariableW(L"SteamGameId", std::to_wstring(APP_ID).c_str());
                m_dll = LoadLibraryW(dll.c_str());
                if (!m_dll) throw std::runtime_error("no " + U(dll));
                char err[1024]{};
                if (call<int>("SteamAPI_InitFlat", static_cast<char*>(err))) throw std::runtime_error(err);
                m_pump = true;
            }
            if (!m_dll) throw std::runtime_error("the game has no steam_api64.dll loaded");
            m_user = call<void*>("SteamAPI_SteamUser_v023");
            m_friends = call<void*>("SteamAPI_SteamFriends_v018");
            m_msgs = call<void*>("SteamAPI_SteamNetworkingMessages_SteamAPI_v002");
            m_utils = call<void*>("SteamAPI_SteamNetworkingUtils_SteamAPI_v004");
            if (!m_user || !m_friends || !m_msgs || !m_utils) throw std::runtime_error("Steam is not running");
            m_send = reinterpret_cast<decltype(m_send)>(GetProcAddress(m_dll, "SteamAPI_ISteamNetworkingMessages_SendMessageToUser"));
            m_receive = reinterpret_cast<decltype(m_receive)>(GetProcAddress(m_dll, "SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel"));
            m_release = reinterpret_cast<decltype(m_release)>(GetProcAddress(m_dll, "SteamAPI_SteamNetworkingMessage_t_Release"));
            if (!m_send || !m_receive || !m_release) throw std::runtime_error("steam_api64.dll lacks the message functions");
            m_me = call<uint64_t>("SteamAPI_ISteamUser_GetSteamID", m_user);
            my_id = std::to_string(m_me);
            if (!start && !watch_shutdown(m_dll)) log("spelets SteamAPI_Shutdown hittades inte: Steam kan avbryta spelets stängning");
            call<void>("SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess", m_utils);
            // Steam sends at SendRateMin, 256 KB/s by default, whatever the line takes (meigrafd's fork, 0.3.32).
            bool took = true;
            for (const auto& [key, value] : {std::pair{11, 4 << 20}, std::pair{10, 2 << 20}})
                took = call<bool>("SteamAPI_ISteamNetworkingUtils_SetConfigValue", m_utils, key, 1, intptr_t{0}, 1, static_cast<const void*>(&value)) && took;
            log(std::string{"Steam SendRateMin/Max satta: "} + (took ? "ja" : "nej"));
            // Accepted from anyone: friend-list traffic comes from many. Only game traffic
            // picks the peer, one guest at a time (receive).
            hook(CB_SESSION_REQUEST, sizeof(SteamIdentity), [this](void* p) { call<bool>("SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser", m_msgs, static_cast<const void*>(p)); });
            hook(CB_PERSONA_CHANGE, 16, [this](void* p) {
                const auto id = *static_cast<uint64_t*>(p);
                {
                    const std::lock_guard lock{m_lock};
                    if (!m_wanted.erase(id)) return;
                }
                const auto n = persona(id);
                if (!n.empty() && n != "[unknown]") event("steam|0|name|" + std::to_string(id) + "|" + field(n));
            });
            hook(CB_JOIN_REQUESTED, 264, [this](void* p) {
                const char* text = static_cast<const char*>(p) + 8;
                const auto host = join_host(std::string_view{text, strnlen(text, 256)});
                if (!host.empty()) event("steam|0|joinrequest|" + field(host));
            });
        }
        ~SteamLink() override { for (const auto& h : m_hooks) try { call<void>("SteamAPI_UnregisterCallback", static_cast<SteamCallback*>(h.get())); } catch (const std::exception&) {} }

        const char* kind() const override { return "steam"; }
        uint64_t me() const { return m_me; }
        Lines hello_lines() override { return {"steam|0|me|" + my_id + "|" + encode_code(m_me)}; }
        std::optional<std::string> peer_id() override { return m_peer ? std::optional{std::to_string(m_peer)} : std::nullopt; }
        void clear_peer() override { m_peer = 0; }
        void join(uint64_t id) { m_peer = id; }

        void send(std::string_view data, bool reliable) override { if (m_peer) post(m_peer, data, reliable ? SEND_RELIABLE : SEND_NO_NAGLE, 0); }
        void send_q(const std::string& to, std::string_view data) override { if (digits(to) && to.size() < 20) post(number<uint64_t>(to), data, SEND_RELIABLE, 1); }
        Lines receive() override
        {
            Lines out;
            drain(0, [&](uint64_t from, std::string data) {
                const double now = monotonic();
                const bool hello = data.starts_with("hello|");
                // The first guest becomes the peer; a new one saying hello replaces a guest
                // that has gone quiet (it restarted its game).
                if (!m_peer || (from != m_peer && hello && now - m_heard > 10.0))
                {
                    m_peer = from;
                    event("steam|0|peer|" + std::to_string(from));
                }
                if (from == m_peer) { m_heard = now; out.push_back(std::move(data)); }
                else if (hello) post(from, "full|0", SEND_RELIABLE, 0);
            });
            return out;
        }
        Mail receive_q() override
        {
            Mail out;
            drain(1, [&](uint64_t from, std::string data) { out.emplace_back(std::to_string(from), std::move(data)); });
            return out;
        }
        void tick() override { if (m_pump) call<void>("SteamAPI_RunCallbacks"); }
        Lines take_events() override { const std::lock_guard lock{m_lock}; return std::exchange(m_events, {}); }

        Lines friends() const // steam|0|friend lines of those online
        {
            Lines out;
            const int n = call<int>("SteamAPI_ISteamFriends_GetFriendCount", m_friends, 4);
            for (int i = 0; i < n; ++i)
            {
                const auto id = call<uint64_t>("SteamAPI_ISteamFriends_GetFriendByIndex", m_friends, i, 4);
                if (online(id)) out.push_back("steam|0|friend|" + std::to_string(id) + "|" + field(persona(id)));
            }
            return out;
        }
        std::string status(uint64_t id) const { return "steam|0|status|" + std::to_string(id) + "|" + field(persona(id)) + "|" + (online(id) ? "1" : "0"); }
        // Steam's name for an id now; for a stranger Steam is asked and the name comes later as an event.
        std::string name(uint64_t id)
        {
            {
                const std::lock_guard lock{m_lock};
                m_wanted.insert(id);
            }
            if (call<bool>("SteamAPI_ISteamFriends_RequestUserInformation", m_friends, id, true)) return "";
            {
                const std::lock_guard lock{m_lock};
                m_wanted.erase(id);
            }
            const auto n = persona(id); // not under the lock: the game's thread may hold Steam's and wait for ours
            return n == "[unknown]" ? "" : n;
        }
        void presence(const std::string& mode, const std::string& world) const
        {
            if (mode.empty() || mode == "menu") { call<void>("SteamAPI_ISteamFriends_ClearRichPresence", m_friends); return; }
            const auto set = [&](const char* key, const std::string& v) { call<bool>("SteamAPI_ISteamFriends_SetRichPresence", m_friends, key, v.c_str()); };
            set("status", strip("Co-op: " + mode + " " + world).substr(0, 255));
            set("connect", mode == "host" ? "-coopJoin=" + my_id : "");
        }
        bool invite(uint64_t id) const
        {
            const auto text = "-coopJoin=" + my_id;
            return call<bool>("SteamAPI_ISteamFriends_InviteUserToGame", m_friends, id, text.c_str());
        }
    };
} // namespace coopsync::net
