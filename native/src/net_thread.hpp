// The network part in the game: one thread runs the bridge, and lines go to and from the mod
// through two queues in memory.
//   CoopNativeNetChosen()         -> true when this is to run instead of coopnet.exe
//   CoopNativeNetStart(arguments) -> true when the thread runs (also when it already did)
//   CoopNativeNetSend(line)       -> true
//   CoopNativeNetRecv()           -> lines ending in \n, or nil when nothing came
//   CoopNativeNetAlive()          -> seconds since the thread last went round, nil when it does not run
#pragma once


#include "net_bridge.hpp"

namespace coopsync::net
{
    constexpr double FAULTS_WITHIN = 60.0;
    constexpr int FAULTS_MOST = 10, RENEWALS_MOST = 3;

    struct Options { fs::path dir, savedir, dll; bool udp = false; int listen = 0; std::string peer; double loss = 0; };

    inline fs::path absolute(const std::string& p) { return fs::path{fs::absolute(P(p)).native()}.lexically_normal(); }
    inline fs::path localappdata()
    {
        wchar_t dir[MAX_PATH * 4]{};
        GetEnvironmentVariableW(L"LOCALAPPDATA", dir, static_cast<DWORD>(std::size(dir)));
        return dir;
    }
    inline fs::path default_savedir() { return localappdata() / L"Voyage" / L"Saved" / L"SaveGames" / L"Coop"; }
    // The command line of coopnet.py; what only a process of its own needs is passed over.
    inline Options parse_options(const Lines& a)
    {
        Options o;
        o.savedir = default_savedir();
        for (size_t i = 0; i < a.size(); ++i)
        {
            const auto next = [&] { return ++i < a.size() ? a[i] : throw std::invalid_argument("value missing"); };
            if (a[i] == "--dir") o.dir = absolute(next());
            else if (a[i] == "--savedir") o.savedir = absolute(next());
            else if (a[i] == "--dll") o.dll = absolute(next());
            else if (a[i] == "--udp") o.udp = true;
            else if (a[i] == "--listen") o.listen = number<int>(next());
            else if (a[i] == "--peer") o.peer = next();
            else if (a[i] == "--loss") o.loss = std::stod(next());
            else if (a[i] == "--gamepid") next();
        }
        if (o.dir.empty()) throw std::invalid_argument("--dir missing");
        return o;
    }

    // The mutex coopnet.exe takes for an io folder: never two of them for one game.
    inline HANDLE claim_dir(const fs::path& io)
    {
        const HANDLE h = CreateMutexW(nullptr, FALSE, wide("Local\\CaretakersCoopnet-" + sha256(lower(U(io))).substr(0, 32)).c_str());
        if (h && GetLastError() == ERROR_ALREADY_EXISTS) { CloseHandle(h); return nullptr; }
        return h;
    }
    // Everything but the way to the other player, which Steam wants made on the game's thread.
    inline std::unique_ptr<Bridge> make_bridge(const Options& o, std::unique_ptr<Link> link, const fs::path& mod, double since)
    {
        if (is_dir(o.savedir))
            if (const auto back = Saves{o.savedir}.recover_leftover(); !back.empty()) log("återställde singleplayer-filer från förra sessionen: " + join(back, ", "));
        std::unique_ptr<LanLink> lan;
        try { lan = std::make_unique<LanLink>(); } catch (const std::exception& e) { log("LAN saknas: " + describe(e)); }
        auto out = std::make_unique<Bridge>(o.dir, std::move(link), o.savedir, std::move(lan));
        out->reporter = std::make_shared<Reporter>(Reporter::load_webhook(mod), ReportPaths{o.dir, localappdata()}, since);
        out->reporter->begin();
        // UDP is the bench and the split screen, where player 2 runs from a mirror.
        out->updater = std::make_shared<Updater>(o.udp ? fs::path{} : mod);
        out->updater->check();
        return out;
    }

    // Waits 2 ms or until something is sent. A plain wait takes Windows' tick, 15.6 ms.
    class Pace
    {
        HANDLE m_timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* high resolution */, TIMER_ALL_ACCESS);

      public:
        const HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        void wait() const
        {
            LARGE_INTEGER due;
            due.QuadPart = -20000;
            if (!m_timer || !SetWaitableTimer(m_timer, &due, 0, nullptr, nullptr, FALSE)) { WaitForSingleObject(wake, 2); return; }
            const HANDLE both[]{wake, m_timer};
            WaitForMultipleObjects(2, both, FALSE, 100);
        }
    };

    class Engine
    {
        std::mutex m_lock;
        std::string m_from_mod, m_to_mod;
        std::atomic<double> m_beat{0};
        Pace m_pace;
        Options m_o;
        fs::path m_mod;
        double m_since = 0;
        std::atomic<Bridge*> m_bridge{nullptr};

        void run(std::unique_ptr<Link> link)
        {
            // A coopnet.exe of the game that just closed may still be sending its last copy.
            HANDLE taken;
            while ((taken = claim_dir(m_o.dir)) == nullptr) { m_beat = monotonic(); Sleep(200); }
            const Handle claim{taken}; // given back if the thread ends: lobby.lua starts coopnet.exe then
            open_log(m_o.dir / L"coopnet.log");
            log(U(m_o.dir) + " (" + link->kind() + ", i spelet)");
            std::unique_ptr<Bridge> bridge;
            while (!bridge)
            {
                try { bridge = make_bridge(m_o, std::move(link), m_mod, m_since); }
                catch (const std::exception& e) { log("startar inte: " + describe(e)); return; }
            }
            const struct Known { std::atomic<Bridge*>& b; ~Known() { b = nullptr; } } known{m_bridge};
            m_bridge = bridge.get();
            double reported = monotonic(), complained = 0, counted = reported;
            int faults = g_faults, renewals = 0;
            for (;;)
            {
                const double now = monotonic();
                m_beat = now;
                std::string text;
                { const std::lock_guard lock{m_lock}; text.swap(m_from_mod); }
                Lines lines;
                if (!text.empty()) { lines = split(text, '\n'); lines.pop_back(); }
                try
                {
                    bridge->step(now, lines);
                    bridge->reporter->keep_log(now);
                }
                catch (const std::exception& e) { count_fault(e); if (now - complained > 1) { complained = now; log("fel i slingan: " + describe(e)); } }
                mend_stack();
                if (const auto out = bridge->take_lua(); !out.empty())
                {
                    const std::lock_guard lock{m_lock};
                    for (const auto& l : out) { m_to_mod += l; m_to_mod += '\n'; }
                }
                // One is skipped and the session goes on; many mean that what the bridge holds is not to be trusted.
                if (now - counted > FAULTS_WITHIN) { counted = now; faults = g_faults; }
                if (g_faults - faults >= FAULTS_MOST)
                {
                    // Never deleted: taking ruined memory down would end the game.
                    Bridge* was = bridge.release();
                    m_bridge = nullptr;
                    if (++renewals > RENEWALS_MOST) { log("för många minnesfel, nätdelen i spelet slutar"); was->let_go(); return; }
                    log("många minnesfel, nätdelen börjar om (" + std::to_string(renewals) + " av " + std::to_string(RENEWALS_MOST) + ")");
                    bridge = std::make_unique<Bridge>(*was);
                    m_bridge = bridge.get();
                    counted = now;
                    faults = g_faults;
                }
                if (now - reported > 10)
                {
                    reported = now;
                    log("skickat " + std::to_string(bridge->sent) + ", mottaget " + std::to_string(bridge->received));
                }
                m_pace.wait();
            }
        }

      public:
        Engine(Options o, fs::path mod) : m_o(std::move(o)), m_mod(std::move(mod)) {}
        void start()
        {
            m_since = now_unix();
            m_beat = monotonic();
            make_dirs(m_o.dir);
            std::unique_ptr<Link> link;
            if (m_o.udp) link = std::make_unique<UdpLink>(m_o.listen, m_o.peer, m_o.loss);
            else
            {
                try { link = std::make_unique<SteamLink>(m_o.dll); }
                catch (const std::exception& e) { link = std::make_unique<NoSteamLink>(describe(e)); }
            }
            start_thread([this, l = std::move(link)]() mutable {
                // Nothing may leave the thread: it would take the game with it.
                try { run(std::move(l)); } catch (const std::exception&) {}
                m_beat = 0;
            });
        }
        void send(std::string_view line)
        {
            { const std::lock_guard lock{m_lock}; m_from_mod += line; m_from_mod += '\n'; }
            SetEvent(m_pace.wake);
        }
        std::string receive() { const std::lock_guard lock{m_lock}; return std::exchange(m_to_mod, {}); }
        std::optional<double> quiet() const { const double b = m_beat; return b > 0 ? std::optional{monotonic() - b} : std::nullopt; }
        // The process ends and its threads are gone, maybe holding a lock: no lock is taken here.
        void end()
        {
            Bridge* b = m_bridge;
            if (!b) return;
            b->reporter->keep_log(0, true);
            if (g_moving == 0 && (b->guarding() || b->unsettled())) Saves{m_o.savedir}.recover_leftover();
        }
    };
    inline Engine* g_engine = nullptr; // never deleted: its thread uses it to the end

    inline fs::path mod_dir() // <mod>\dlls\main.dll
    {
        HMODULE self{};
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&mod_dir), &self);
        wchar_t path[2048]{};
        GetModuleFileNameW(self, path, 2048);
        return fs::path{path}.parent_path().parent_path();
    }
    // dll or exe: -coopNet=<which> on the game's command line, then coopnet_val.txt in the mod folder.
    // Without either a nightly runs the dll and a stable release the exe.
    inline bool chosen()
    {
        const std::wstring_view line = GetCommandLineW();
        if (line.find(L"-coopNet=dll") != std::wstring_view::npos) return true;
        if (line.find(L"-coopNet=exe") != std::wstring_view::npos) return false;
        // Its letters only: Windows' programs may add a byte order mark or write two bytes a letter.
        auto text = lower(read_or(mod_dir() / L"coopnet_val.txt", 16));
        std::erase_if(text, [](char c) { return c < 'a' || c > 'z'; });
        if (text == "dll" || text == "exe") return text == "dll";
        return is_nightly(parse_version(release_version(mod_dir())));
    }
    // Before the title screen: Continue must not offer a world a crash left among the game's saves.
    inline void loaded()
    {
        if (g_engine) return; // made again by UE4SS' Reinstall while the thread, maybe in a session, runs
        try { if (chosen() && is_dir(default_savedir())) Saves{default_savedir()}.recover_leftover(); } catch (const std::exception&) {}
    }
    inline bool start(const std::string& arguments)
    {
        try
        {
            if (g_engine && g_engine->quiet()) { g_engine->receive(); return true; }
            int n = 0;
            wchar_t** words = CommandLineToArgvW(wide("x " + arguments).c_str(), &n);
            Lines a;
            for (int i = 1; i < n; ++i) a.push_back(utf8(words[i]));
            LocalFree(words);
            auto engine = std::make_unique<Engine>(parse_options(a), mod_dir());
            engine->start();
            g_engine = engine.release();
            return true;
        }
        catch (const std::exception&) { return false; }
    }
    inline void end_plain() { try { if (g_engine) g_engine->end(); } catch (...) {} }
    inline void ending() { __try { end_plain(); } __except (EXCEPTION_EXECUTE_HANDLER) {} }
} // namespace coopsync::net
