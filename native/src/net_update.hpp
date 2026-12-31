// Updates from the public GitHub releases. Port of coopnet/update.py, which says why, except for
// the end: this runs inside the game, so the installer is started before the game is closed (it
// waits for that), and on Linux the files are swapped under the running game.
#pragma once


#include "net_http.hpp"
#include "net_zip.hpp"

namespace coopsync::net
{
    using Version = std::vector<int>;
    inline Version parse_version(std::string_view text) // empty when it is none
    {
        auto t = strip(text);
        if (t.starts_with("v")) t.erase(0, 1);
        std::string night;
        if (const auto at = t.find("-n"); at != std::string::npos) { night = t.substr(at + 2); t.resize(at); if (!digits(night)) return {}; }
        const auto p = split(t, '.');
        if (p.size() != 3) return {};
        Version out;
        for (const auto& s : p) { if (!digits(s) || s.size() > 9) return {}; out.push_back(number<int>(s)); }
        if (!night.empty()) { if (night.size() > 9) return {}; out.push_back(number<int>(night)); }
        return out;
    }
    inline bool is_nightly(const Version& v) { return v.size() > 3; }
    // The nightlies of 0.2.98 come before 0.2.98 itself.
    inline Version order(Version v) { if (!is_nightly(v)) v.push_back(INT_MAX); return v; }
    inline std::string show(const Version& v)
    {
        char t[64];
        snprintf(t, sizeof(t), "%d.%d.%02d", v[0], v[1], v[2]);
        return t + (is_nightly(v) ? "-n" + std::to_string(v[3]) : "");
    }
    struct Asset { std::string url, sha; uint64_t size = 0; };
    inline std::optional<Asset> pick_setup(const json& release, bool wine)
    {
        for (const auto& a : release.value("assets", json::array()))
        {
            const auto name = a.value("name", ""), digest = a.contains("digest") && a["digest"].is_string() ? a["digest"].get<std::string>() : "";
            const bool fits = wine ? name.ends_with("-manual.zip") : name.starts_with("Caretakers-Multiplayer-Setup-") && name.ends_with(".exe");
            if (fits && digest.starts_with("sha256:")) return Asset{a.at("browser_download_url"), lower(digest.substr(7)), a.value("size", uint64_t{0})};
        }
        return {};
    }
    // The [update] section; empty when there is none.
    inline std::map<std::string, std::string> read_ini(const fs::path& p)
    {
        std::map<std::string, std::string> out;
        bool in = false;
        for (const auto& raw : split(replaced(read_or(p), "\r", ""), '\n'))
        {
            const auto line = strip(raw);
            if (line.empty() || line[0] == '#' || line[0] == ';') continue;
            if (line[0] == '[') { in = line == "[update]"; continue; }
            const auto at = line.find_first_of("=:");
            if (in && at != std::string::npos) out[lower(strip(line.substr(0, at)))] = strip(line.substr(at + 1));
        }
        return out;
    }
    inline std::string release_version(const fs::path& mod) // Scripts/release.lua: return "x.y.z"
    {
        const auto text = read_or(mod / L"Scripts" / L"release.lua");
        for (size_t at = 0; (at = text.find('"', at)) != std::string::npos; ++at)
        {
            const auto end = text.find('"', at + 1);
            if (end == std::string::npos) return "";
            const auto t = text.substr(at + 1, end - at - 1);
            if (!parse_version(t).empty()) return t;
        }
        return "";
    }

    class Updater : public std::enable_shared_from_this<Updater>
    {
        fs::path m_mod;
        bool m_wine;
        std::map<std::string, std::string> m_urls;
        bool m_enabled = false;
        Version m_version;
        std::mutex m_lock; // what follows: the worker threads use it too
        std::string m_channel;
        Version m_latest;
        std::optional<Asset> m_asset;
        fs::path m_ready;
        bool m_busy = false;
        Mailbox m_events;

        fs::path game() const // <game>\Voyage\Binaries\Win64\ue4ss\Mods\CoopSync; empty when copied in elsewhere
        {
            auto p = m_mod;
            for (int i = 0; i < 6; ++i) { if (p == p.parent_path()) return {}; p = p.parent_path(); }
            return p;
        }
        void run(void (Updater::*work)())
        {
            {
                const std::lock_guard lock{m_lock};
                if (m_busy) return;
                m_busy = true;
            }
            std::thread([self = shared_from_this(), work] {
                try { ((*self).*work)(); }
                catch (const std::exception& e)
                {
                    self->m_events.put("update|0|error|" + field(describe(e)));
                    log("uppdatering: " + describe(e));
                }
                const std::lock_guard lock{self->m_lock};
                self->m_busy = false;
            }).detach();
        }
        std::string channel() { const std::lock_guard lock{m_lock}; return m_channel; }
        std::optional<std::pair<Version, Asset>> release(const std::string& which) const
        {
            const auto r = json::parse(http(L"GET", m_urls.at(which), "Caretakers-Multiplayer-updater", "Accept: application/vnd.github+json").body);
            const auto v = parse_version(r.value("tag_name", ""));
            const auto a = pick_setup(r, m_wine);
            return !v.empty() && a ? std::optional{std::pair{v, *a}} : std::nullopt;
        }
        void look(bool asked)
        {
            for (;;)
            {
                const auto chosen = channel();
                auto best = release("stable");
                if (chosen == "nightly") try
                {
                    const auto n = release("nightly");
                    if (n && (!best || order(n->first) > order(best->first))) best = n;
                }
                catch (const std::exception& e) { log("nightly gick inte att läsa: " + describe(e)); }
                const std::lock_guard lock{m_lock};
                if (chosen != m_channel) { asked = true; continue; } // the player switched meanwhile
                if (!best) return;
                log("senaste version " + show(best->first) + " (" + chosen + "), egen " + show(m_version));
                if (order(best->first) > order(m_version) || (chosen == "stable" && is_nightly(m_version)))
                {
                    m_latest = best->first;
                    m_asset = best->second;
                    m_events.put("update|0|available|" + show(m_latest));
                }
                else if (asked) m_events.put("update|0|latest|" + show(m_version));
                return;
            }
        }
        void look_quietly() { look(false); }
        void look_asked() { look(true); }
        void download()
        {
            Asset asset;
            Version version;
            {
                const std::lock_guard lock{m_lock};
                if (!m_asset) return;
                asset = *m_asset;
                version = m_latest;
            }
            wchar_t temp[MAX_PATH + 1]{};
            GetTempPathW(MAX_PATH + 1, temp);
            const auto to = fs::path{temp} / P(asset.url.substr(asset.url.rfind('/') + 1)).filename();
            {
                const Handle out{CreateFileW(to.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)};
                if (!out) fail_win(to);
                int64_t step = -1;
                http(L"GET", asset.url, "Caretakers-Multiplayer-updater", "Accept: application/vnd.github+json", {}, [&](std::string_view block, uint64_t got, uint64_t total) {
                    write_all(out.h, block, to);
                    const auto pct = static_cast<int64_t>(100 * got / std::max<uint64_t>(1, total ? total : asset.size));
                    if (pct / 5 != step) { step = pct / 5; m_events.put("update|0|progress|" + std::to_string(pct)); }
                });
            }
            if (hash_file(to, BCRYPT_SHA256_ALGORITHM) != asset.sha) { discard(to); throw std::runtime_error("checksum mismatch"); }
            bool switched = false;
            {
                const std::lock_guard lock{m_lock};
                switched = !m_asset || m_asset->url != asset.url;
                if (!switched) m_ready = to;
            }
            if (switched) return look(true);
            m_events.put("update|0|ready|" + show(version));
        }
        void install()
        {
            fs::path ready;
            {
                const std::lock_guard lock{m_lock};
                ready = m_ready;
            }
            if (ready.empty()) throw std::runtime_error("no update downloaded");
            const auto dir = game();
            if (dir.empty()) throw std::runtime_error("the game folder was not found");
            if (m_wine) return unzip_over(dir, ready);
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            const auto params = L"/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /RESTARTGAME=1 /DIR=\"" + dir.native() + L"\"";
            SHELLEXECUTEINFOW s{};
            s.cbSize = sizeof(s);
            s.fMask = SEE_MASK_NOASYNC;
            s.lpVerb = runner.c_str();
            s.lpFile = ready.c_str();
            s.lpParameters = params.c_str();
            const bool ok = ShellExecuteExW(&s) != 0;
            const DWORD why = GetLastError();
            CoUninitialize();
            log("installerar " + U(ready) + ": " + (ok ? "ok" : std::to_string(why)));
            if (ok) m_events.put("update|0|installing");
            else if (why == ERROR_CANCELLED) m_events.put("update|0|declined");
            else fail_win(ready, why);
        }
        // Linux: the manual zip over the game folder. The game's own DLLs are loaded, so every
        // existing file is moved aside first (*.old, removed at the next start).
        void unzip_over(const fs::path& dir, const fs::path& zip)
        {
            const Moving busy;
            const ZipReader z{read_file(zip)};
            std::vector<std::pair<fs::path, std::string>> files;
            for (const auto& e : z.entries) // all of it read and checked before the first file is touched
            {
                const auto p = split(e.name, '/');
                if (e.dir || p[0] != "Voyage" || e.name.find_first_of("\\:") != std::string::npos || std::find(p.begin(), p.end(), "..") != p.end()) continue;
                files.emplace_back(dir / P(e.name).make_preferred(), z.read(e));
            }
            if (files.empty()) throw std::runtime_error("nothing to install in the zip");
            struct Step { fs::path to; bool had; };
            std::vector<Step> done;
            try
            {
                for (const auto& [to, data] : files)
                {
                    make_dirs(to.parent_path());
                    fs::path fresh = to, old = to;
                    fresh += L".new";
                    old += L".old";
                    const bool had = present(to);
                    done.push_back({to, had});
                    write_plain(fresh, data);
                    if (had) replace(to, old);
                    replace(fresh, to);
                }
            }
            catch (...)
            {
                // Half of one version and half of another would not start.
                for (const auto& [to, had] : done)
                {
                    fs::path fresh = to, old = to;
                    fresh += L".new";
                    old += L".old";
                    discard(fresh);
                    if (!had) discard(to);
                    else if (present(old)) MoveFileExW(old.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING);
                }
                throw;
            }
            log("installerade " + U(zip) + " i " + U(dir));
            m_events.put("update|0|installed");
        }
        void save_channel(const std::string& name)
        {
            {
                const std::lock_guard lock{m_lock};
                m_channel = name;
                m_latest.clear();
                m_asset.reset();
                m_ready.clear();
            }
            try { write_whole(m_mod / L"update_channel.txt", name + "\n"); }
            catch (const std::exception& e) { log("uppdateringskanalen gick inte att spara: " + describe(e)); }
            check(true);
        }

      public:
        std::wstring runner = L"runas"; // tests start their stand-in without the prompt

        static std::map<std::string, std::string> github()
        {
            const std::string base = "https://api.github.com/repos/Bemno/Caretakers-Multiplayer";
            return {{"stable", base + "/releases/latest"}, {"nightly", base + "-nightly/releases/latest"}};
        }
        // An empty mod folder: no updates (the test bench, a split screen's mirror).
        explicit Updater(const fs::path& mod, std::map<std::string, std::string> urls = github(), std::optional<bool> wine = {})
            : m_mod(mod), m_wine(wine.value_or(wine_version() != nullptr)), m_urls(std::move(urls))
        {
            if (mod.empty()) return;
            if (!game().empty()) walk(mod, [](const fs::path& p, const std::string& rel) { if (rel.ends_with(".old")) discard(p); });
            const auto shipped = release_version(mod);
            auto ini = read_ini(mod / L"update.ini");
            // The Linux launcher installs without update.ini.
            if (ini.empty() && m_wine && !shipped.empty()) ini["version"] = shipped;
            m_enabled = !ini.empty() && !(ini.contains("enabled") && ini["enabled"] == "0");
            m_version = parse_version(ini["version"]);
            // Updated by that launcher over a manual zip, update.ini kept its old number.
            if (const auto v = parse_version(shipped); !v.empty() && (m_version.empty() || order(v) > order(m_version))) m_version = v;
            m_channel = strip(read_or(mod / L"update_channel.txt"));
            if (!m_urls.contains(m_channel)) m_channel = !m_version.empty() && is_nightly(m_version) ? "nightly" : "stable";
        }
        Lines take_events() { return m_events.take(); }
        json state() // for tests
        {
            const std::lock_guard lock{m_lock};
            return {{"busy", m_busy}, {"enabled", m_enabled}, {"version", m_version}, {"channel", m_channel}, {"ready", U(m_ready)}};
        }
        void check(bool asked = false)
        {
            if (!m_enabled || m_version.empty()) { if (asked) m_events.put("update|0|unavailable"); return; }
            run(asked ? &Updater::look_asked : &Updater::look_quietly);
        }
        void command(const Lines& a)
        {
            const auto cmd = arg(a, 0);
            if (cmd == "get")
            {
                bool go;
                { const std::lock_guard lock{m_lock}; go = m_asset && m_ready.empty(); }
                if (go) run(&Updater::download);
            }
            else if (cmd == "check") check(true);
            else if (cmd == "install") run(&Updater::install);
            else if (cmd == "channel" && m_enabled)
            {
                if (a.size() > 1 && m_urls.contains(a[1])) save_channel(a[1]);
                m_events.put("update|0|channel|" + channel());
            }
        }
    };
} // namespace coopsync::net
