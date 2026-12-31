// The multiplayer worlds and the guard over the singleplayer saves. Port of coopnet/saves.py,
// which says why each rule is there; both read each other's vault.
#pragma once

#include "net_util.hpp"

namespace coopsync::net
{
    // Set while files are being moved: the thread is gone when the process ends, and the
    // clean-up done then must not start in the middle of that (net_thread.hpp).
    inline std::atomic<int> g_moving{0};
    struct Moving { Moving() { ++g_moving; } ~Moving() { --g_moving; } };

    inline uint64_t process_start(DWORD pid)
    {
        const Handle h{OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)};
        DWORD code = 0;
        FILETIME made, a, b, c;
        if (!h || !GetExitCodeProcess(h.h, &code) || code != STILL_ACTIVE || !GetProcessTimes(h.h, &made, &a, &b, &c)) return 0;
        return quad(made);
    }

    inline bool auto_name(std::string_view n) // Auto-<world>-<yyyymmdd>-<hhmmss>
    {
        return n.starts_with("Auto-") && n.size() > 21 && n[n.size() - 7] == '-' && n[n.size() - 16] == '-'
            && digits(n.substr(n.size() - 6)) && digits(n.substr(n.size() - 15, 8));
    }
    inline bool account_name(std::string_view file) // Account.sav and the game's backups Account_<date>.sav
    {
        const auto n = lower(file);
        if (!n.starts_with("account") || !n.ends_with(".sav") || n.size() < 11) return false;
        const auto mid = n.substr(7, n.size() - 11);
        return mid.empty() || (mid.size() > 1 && mid[0] == '_' && mid.find_first_not_of("0123456789_-") == std::string::npos);
    }

    inline void move_all(const fs::path& src, const fs::path& dst, const std::set<std::string>& skip = {})
    {
        if (!is_dir(src)) return;
        make_dirs(dst);
        Lines names;
        for (int left = 20;; --left)
        {
            try { names = list_dir(src); break; }
            catch (const fs::filesystem_error& e)
            {
                const int code = e.code().value();
                if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return;
                if (code != ERROR_ACCESS_DENIED || !left) throw;
                Sleep(100);
            }
        }
        for (const auto& f : names)
        {
            if (skip.contains(f)) continue;
            const auto a = src / P(f), b = dst / P(f);
            if (is_dir(a)) { move_all(a, b); remove_tree(a); continue; }
            try { replace(a, b); }
            catch (const fs::filesystem_error& e) { if (e.code().value() != ERROR_FILE_NOT_FOUND && e.code().value() != ERROR_PATH_NOT_FOUND) throw; }
        }
    }

    class Saves
    {
        static constexpr double AFTER = 10.0;
        fs::path m_root, m_backups, m_vault, m_owner;

        Lines ids() const
        {
            Lines out;
            for (const auto& d : list_or(m_root)) if (digits(d) && is_dir(m_root / P(d))) out.push_back(d);
            return out;
        }
        std::vector<fs::path> watched() const
        {
            std::vector<fs::path> out;
            for (const auto& id : ids())
            {
                for (const auto& f : list_or(m_root / P(id))) if (f.ends_with(".sav") && !account_name(f)) out.push_back(m_root / P(id) / P(f));
                for (const auto& f : list_or(m_backups / P(id))) if (!account_name(f)) out.push_back(m_backups / P(id) / P(f));
            }
            return out;
        }
        std::pair<bool, std::optional<double>> owners() const // (another process is in the session, when it was last alive)
        {
            bool others = false;
            std::optional<double> seen;
            for (const auto& f : list_or(m_vault))
            {
                if (!f.starts_with("owner-")) continue;
                const auto p = split(f, '-');
                if (p.size() != 3 || !digits(p[1]) || !digits(p[2])) continue;
                const auto path = m_vault / P(f);
                const auto s = stat(path);
                if (!s) continue;
                seen = std::max(seen.value_or(0), s->mtime);
                const auto started = path == m_owner ? 0 : process_start(number<DWORD>(p[1]));
                if (started && started == number<uint64_t>(p[2])) others = true;
            }
            return {others, seen};
        }
        void alive() const
        {
            if (!present(m_owner)) write_plain(m_owner, "");
            set_mtime(m_owner, now_unix());
        }
        void drop_vault() const
        {
            // The manifest first: without the copies it names, the next start could not go on.
            discard(m_vault / L"manifest.json");
            remove_tree(m_vault);
        }
        void set_aside(const fs::path& p) const
        {
            const auto dir = store / L".borttagna" / L"singleplayer";
            make_dirs(dir);
            replace(p, dir / P(stamp("%Y%m%d_%H%M%S") + "_" + U(p.filename())));
        }
        Lines put_back(std::optional<double> until = {}) const
        {
            const auto manifest = m_vault / L"manifest.json";
            Lines touched;
            if (!present(manifest)) return touched;
            json m, dirs;
            try
            {
                m = json::parse(read_file(manifest));
                dirs = m.at("_dirs");
                m.erase("_dirs");
                for (const auto& [path, info] : m.items()) { info.at("copy").get_ref<const std::string&>(); info.at("size").get<uint64_t>(); info.at("mtime").get<double>(); }
                for (const auto& d : dirs) { d.at(0).get_ref<const std::string&>(); d.at(1).get_ref<const std::string&>(); }
            }
            catch (const std::exception&) { log("vakten: manifestet går inte att läsa, börjar om"); return {}; }
            std::exception_ptr held; // one file held by another program does not keep the rest
            const auto newer = [&](const Stat& s) { return until && std::max(s.mtime, s.ctime) > *until; };
            for (const auto& [name, info] : m.items()) try
            {
                const auto path = P(name);
                if (account_name(U(path.filename()))) continue;
                if (const auto s = stat(path))
                {
                    if ((s->size == info["size"].get<uint64_t>() && s->mtime == info["mtime"].get<double>()) || newer(*s)) continue;
                    set_aside(path);
                }
                make_dirs(path.parent_path());
                copy_whole(P(info["copy"].get<std::string>()), path);
                touched.push_back(name);
            }
            catch (const std::exception&) { if (!held) held = std::current_exception(); }
            for (const auto& d : dirs)
            {
                const auto dir = P(d[0].get<std::string>());
                for (const auto& f : list_or(dir)) try
                {
                    const auto path = dir / P(f);
                    const auto s = stat(path);
                    if (!s || f.find(d[1].get<std::string>()) == std::string::npos || m.contains(U(path)) || account_name(f) || newer(*s)) continue;
                    set_aside(path);
                    touched.push_back(U(path));
                }
                catch (const std::exception&) { if (!held) held = std::current_exception(); }
            }
            if (held) std::rethrow_exception(held);
            return touched;
        }

      public:
        fs::path coop, store;
        bool in_session = false;

        explicit Saves(const fs::path& coop_dir) : coop(coop_dir)
        {
            m_root = coop.parent_path();
            m_backups = m_root.parent_path() / L"SaveGameBackups";
            store = m_root.parent_path() / L"CoopWorlds";
            m_vault = store / L".vakt";
            const auto pid = GetCurrentProcessId();
            m_owner = m_vault / P("owner-" + std::to_string(pid) + "-" + std::to_string(process_start(pid)));
            make_dirs(store);
        }
        fs::path cur() const { return in_session ? coop : store; }

        using Found = std::vector<std::pair<std::string, double>>; // newest first
        Found worlds() const { return worlds_in(cur()); }
        // With those another game on this computer has in its session: their slots are not free.
        Found all_worlds() const
        {
            auto out = worlds();
            if (in_session || !owners().first) return out;
            for (const auto& w : worlds_in(coop))
                if (std::none_of(out.begin(), out.end(), [&](const auto& o) { return lower(o.first) == lower(w.first); })) out.push_back(w);
            std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
            return out;
        }
        static Found worlds_in(const fs::path& dir)
        {
            Found out;
            for (const auto& f : list_or(dir))
            {
                if (!f.ends_with(".sav") || f == "_klient.sav" || f == ".sav") continue;
                if (const auto s = stat(dir / P(f))) out.emplace_back(f.substr(0, f.size() - 4), s->mtime);
            }
            std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
            return out;
        }
        std::vector<std::pair<int, double>> sp_slots() const
        {
            std::vector<std::pair<int, double>> out;
            for (const auto& id : ids()) for (const auto& f : list_or(m_root / P(id)))
            {
                if (!f.starts_with(id + "_") || !f.ends_with(".sav")) continue;
                const auto n = f.substr(id.size() + 1, f.size() - id.size() - 5);
                if (!digits(n) || n.size() > 9) continue;
                if (const auto s = stat(m_root / P(id) / P(f))) out.emplace_back(number<int>(n), s->mtime);
            }
            std::sort(out.begin(), out.end());
            return out;
        }
        std::string import_slot(int index) const
        {
            for (const auto& id : ids())
            {
                const auto src = m_root / P(id) / P(id + "_" + std::to_string(index) + ".sav");
                if (!is_file(src)) continue;
                const auto base = stamp("%Y-%m-%d_%H%M") + "_import";
                auto name = base;
                for (int n = 2; present(cur() / P(name + ".sav")); ++n) name = base + std::to_string(n);
                copy_whole(src, cur() / P(name + ".sav"));
                return name;
            }
            throw std::runtime_error("plats " + std::to_string(index) + " finns inte");
        }
        fs::path path(const std::string& name) const // checked: the name cannot leave the folder
        {
            if (name == "_klient" || name.empty() || name[0] == '.' || name.find_first_of("\\/:*?\"<>|") != std::string::npos)
                throw std::invalid_argument("ogiltigt namn '" + name + "'");
            return cur() / P(name + ".sav");
        }
        fs::path existing(const std::string& name) const
        {
            const auto p = path(name);
            if (!is_file(p)) throw std::runtime_error(name + " finns inte");
            return p;
        }
        void rename(const std::string& from, const std::string& to) const
        {
            const auto src = existing(from), dst = path(strip(to));
            if (present(dst)) throw std::runtime_error(to + " finns redan");
            if (!MoveFileExW(src.c_str(), dst.c_str(), 0)) fail_win(src);
        }
        void remove(const std::string& name) const // to .borttagna, so a wrong click can be undone by hand
        {
            const auto src = existing(name);
            make_dirs(store / L".borttagna");
            replace(src, store / L".borttagna" / P(name + "_" + stamp("%Y%m%d_%H%M%S") + ".sav"));
        }
        Lines prune_autosaves(size_t keep) const
        {
            Lines gone;
            for (const auto& [n, t] : worlds()) if (auto_name(n)) gone.push_back(n);
            gone.erase(gone.begin(), gone.begin() + static_cast<ptrdiff_t>(std::min(keep, gone.size())));
            for (const auto& name : gone)
            {
                remove_file(cur() / P(name + ".sav"));
                for (const auto& d : {m_backups / L"Coop", store / L".kopior"})
                    for (const auto& f : list_or(d)) if (f.starts_with(name + "_")) remove_file(d / P(f));
            }
            return gone;
        }

        void guard_on()
        {
            const Moving busy;
            const auto [others, seen] = owners();
            const auto manifest = m_vault / L"manifest.json";
            if (!others && !in_session && present(manifest))
            {
                put_back(seen ? std::optional{*seen + AFTER} : std::nullopt);
                drop_vault();
            }
            if (!present(manifest))
            {
                try
                {
                    make_dirs(m_vault);
                    json m = json::object();
                    int i = 0;
                    for (const auto& p : watched())
                    {
                        const auto copy = m_vault / P(std::to_string(i++) + ".sav");
                        copy_to(p, copy);
                        const auto s = stat(p);
                        if (!s) fail_win(p);
                        m[U(p)] = {{"copy", U(copy)}, {"size", s->size}, {"mtime", s->mtime}};
                    }
                    json dirs = json::array();
                    for (const auto& id : ids())
                    {
                        dirs.push_back({U(m_root / P(id)), ".sav"});
                        dirs.push_back({U(m_backups / P(id)), ""});
                    }
                    m["_dirs"] = dirs;
                    write_whole(manifest, m.dump());
                }
                catch (...) { remove_tree(m_vault); throw; } // a half vault would only fill the disk further
            }
            else put_back();
            alive();
            move_all(store, coop, {".vakt", ".borttagna", ".kopior", "varldar.json", ".kopia", "_klient.sav"});
            in_session = true;
        }
        Lines guard_check()
        {
            const Moving busy;
            if (present(m_owner)) alive();
            return put_back();
        }
        void guard_off()
        {
            const Moving busy;
            in_session = false;
            if (owners().first) { discard(m_owner); return; } // another game on this computer is still in the session
            // Our own mark goes last, with the vault (saves.py says why).
            move_all(coop, store);
            remove_tree(coop);
            move_all(m_backups / L"Coop", store / L".kopior");
            remove_tree(m_backups / L"Coop");
            drop_vault();
        }
        // The player leaves. Throws when a file is held by another program; the vault is then
        // kept, and recover_leftover() goes on with it.
        void guard_end()
        {
            const Moving busy;
            if (!in_session) { clear(); return; }
            in_session = false;
            guard_check();
            guard_off();
        }
        Lines clear()
        {
            const auto [others, seen] = owners();
            Lines touched;
            if (!others) touched = put_back(seen ? std::optional{*seen + AFTER} : std::nullopt);
            guard_off();
            return touched;
        }
        bool left_over() const { return !in_session && present(m_vault / L"manifest.json") && !owners().first; }
        Lines recover_leftover()
        {
            const Moving busy;
            try { return clear(); }
            catch (const std::exception& e) { log("vakten: allt gick inte att lägga tillbaka än: " + describe(e)); return {}; }
        }
    };
} // namespace coopsync::net
