// Bug reports: the logs of this run and the ones before, cleaned and posted to a Discord
// webhook. Port of coopnet/report.py, which says why each part is there. The difference: nothing
// lives on after the game, so the last run is put together at the next start. UE4SS.log is
// written over by then and is therefore copied to live/ as it grows.
#pragma once

#include <Xinput.h>

#include "net_fault.hpp"
#include "net_http.hpp"
#include "net_saves.hpp"
#include "net_scrub.hpp"
#include "net_zip.hpp"

namespace coopsync::net
{
    constexpr uint64_t LOG_TAIL = 3000000, LOG_HEAD = 200000;
    constexpr size_t REPORT_LIMIT = 9500000; // Discord takes 10 MB per webhook call
    constexpr double REPORT_GAP = 60.0, LIVE_EVERY = 0.5, KEEP_WAITING = 7 * 86400.0;

    struct ReportPaths
    {
        std::string io_name;
        fs::path io, mod, ue4ss, ue4ss_log, coopsync_log, coopnet_log, coopsync_prev, coopnet_prev, crashes, base, last, now, send, live, queue;
        std::vector<fs::path> runs; // last, last2, last3

        ReportPaths(const fs::path& io_dir, const fs::path& localappdata) : io_name(U(io_dir.filename())), io(io_dir), mod(io.parent_path().parent_path())
        {
            ue4ss = mod.parent_path().parent_path();
            ue4ss_log = ue4ss / L"UE4SS.log";
            coopsync_log = mod / P("coopsync_" + io_name + ".log");
            coopnet_log = io / L"coopnet.log";
            coopsync_prev = mod / P("coopsync_" + io_name + ".prev.log");
            coopnet_prev = io / L"coopnet.prev.log";
            crashes = localappdata / L"Voyage" / L"Saved" / L"Crashes";
            base = mod / L"reports" / P(io_name);
            last = base / L"last";
            runs = {last, base / L"last2", base / L"last3"};
            now = base / L"now";
            send = base / L"send";
            live = base / L"live";
            queue = base / L"queue";
        }
    };

    inline bool closed_normally(const fs::path& ue4ss_log)
    {
        const auto s = stat(ue4ss_log);
        if (!s) return false;
        try { return read_file(ue4ss_log, s->size > 4000 ? s->size - 4000 : 0).find("Event loop end") != std::string::npos; }
        catch (const std::exception&) { return false; }
    }
    inline json read_json(const fs::path& p)
    {
        try { auto j = json::parse(read_file(p)); if (j.is_object()) return j; } catch (const std::exception&) {}
        return nullptr;
    }
    inline std::vector<fs::path> crash_dumps(const ReportPaths& p)
    {
        std::vector<fs::path> out;
        for (const auto& f : list_or(p.ue4ss)) if (f.starts_with("crash_") && f.ends_with(".dmp")) out.push_back(p.ue4ss / P(f));
        return out;
    }
    inline std::vector<fs::path> crash_folders(const ReportPaths& p)
    {
        std::vector<fs::path> out;
        for (const auto& f : list_or(p.crashes)) if (f.starts_with("UECC-")) out.push_back(p.crashes / P(f));
        return out;
    }
    inline double mtime(const fs::path& p) { const auto s = stat(p); return s ? s->mtime : 0; }
    inline fs::path newest(const std::vector<fs::path>& all, double since)
    {
        fs::path out;
        for (const auto& p : all) if (mtime(p) >= since && (out.empty() || mtime(p) > mtime(out))) out = p;
        return out;
    }
    // logs: where this run's three logs are. ended: the run is over, so a missing "Event loop end" is a crash.
    inline json snapshot(const ReportPaths& p, const fs::path& dest, const std::vector<std::pair<fs::path, std::string>>& logs, double since, const json& names, bool ended, double when)
    {
        remove_tree(dest);
        make_dirs(dest);
        for (const auto& [from, as] : logs) try { copy_to(from, dest / P(as)); } catch (const std::exception&) {}
        const auto crash = newest(crash_folders(p), since), dump = newest(crash_dumps(p), since);
        if (!crash.empty()) copy_tree(crash, dest / L"crash");
        if (!dump.empty()) copy_to(dump, dest / dump.filename());
        const auto log = dest / L"UE4SS.log";
        const bool normal = ended && closed_normally(log);
        // A dump after a normal close is a crash while closing: nothing lost, so no prompt.
        const bool exit_crash = normal && crash.empty() && !dump.empty() && mtime(dump) >= mtime(log);
        const bool crashed = !crash.empty() || (!dump.empty() && !exit_crash) || (ended && !normal);
        json info = {{"time", when}, {"since", since}, {"exit_code", nullptr}, {"crashed", crashed}, {"exit_crash", exit_crash},
                     {"crash_dir", crash.empty() ? json(nullptr) : json(U(crash.filename()))}, {"sent", false}, {"names", names}};
        write_whole(dest / L"info.json", info.dump());
        return info;
    }
    inline void keep_older(const ReportPaths& p)
    {
        remove_tree(p.runs.back());
        for (size_t i = p.runs.size() - 1; i; --i) if (is_dir(p.runs[i - 1])) MoveFileExW(p.runs[i - 1].c_str(), p.runs[i].c_str(), 0);
    }
    // Before the first copy to live/: the run before this one becomes last.
    inline bool save_last_run(const ReportPaths& p)
    {
        const auto session = read_json(p.live / L"session.json"), last = read_json(p.last / L"info.json");
        const double prev = std::max(mtime(p.coopsync_prev), mtime(p.coopnet_prev));
        const double saved = last.is_null() ? 0 : last.value("time", 0.0);
        if (!session.is_null())
        {
            const double when = std::max(prev, mtime(p.live / L"UE4SS.log"));
            const auto drop = [&] { remove_tree(p.live); };
            // coopnet.exe ran after it and saved its own run.
            if (saved > when) { drop(); return false; }
            keep_older(p);
            snapshot(p, p.last, {{p.live / L"UE4SS.log", "UE4SS.log"}, {p.coopsync_prev, U(p.coopsync_log.filename())}, {p.coopnet_prev, "coopnet.log"}},
                     session.value("since", 0.0), session.value("names", json::array()), true, when);
            drop();
            return true;
        }
        // A run with coopnet.exe that ended without a snapshot (power cut, coopnet killed).
        // No snapshot at all: the first start after updating from a version without reports.
        if (!prev || last.is_null() || prev <= saved + 30) return false;
        if (mtime(p.coopnet_prev) <= saved + 30 && read_or(p.coopsync_prev).find("coopnet.exe saknas") != std::string::npos) return false;
        keep_older(p);
        make_dirs(p.last);
        for (const auto& f : {p.coopsync_prev, p.coopnet_prev}) if (present(f)) copy_to(f, p.last);
        write_whole(p.last / L"info.json", json{{"time", now_unix()}, {"since", nullptr}, {"exit_code", nullptr}, {"crashed", true}, {"crash_dir", nullptr}, {"sent", false}, {"partial", true}}.dump());
        return true;
    }
    // Each crash leaves a dump of about 60 MB: only the two newest are kept.
    inline int prune_crashes(const ReportPaths& p)
    {
        int removed = 0;
        for (auto group : {crash_dumps(p), crash_folders(p)})
        {
            std::sort(group.begin(), group.end(), [](const auto& a, const auto& b) { return mtime(a) > mtime(b); });
            for (size_t i = 2; i < group.size(); ++i) { remove_tree(group[i]); if (!present(group[i])) ++removed; }
        }
        return removed;
    }

    inline std::string environment(const ReportPaths& p)
    {
        auto dir = p.ue4ss;
        for (int i = 0; i < 6; ++i) dir = dir.parent_path();
        const auto after = [](const std::string& text, const std::string& key, const char* skip, const char* take) -> std::string {
            const auto at = text.find(key);
            if (at == std::string::npos) return "?";
            const auto from = text.find_first_not_of(skip, at + key.size());
            if (from == std::string::npos) return "?";
            const auto out = text.substr(from, text.find_first_not_of(take, from) - from);
            return out.empty() ? "?" : out;
        };
        return "build=" + after(read_or(dir / L"appmanifest_1783560.acf"), "\"buildid\"", " \t\r\n\"", "0123456789")
             + " ue4ss=" + after(read_or(p.ue4ss_log, 4000), "UE4SS - ", "", "vabcdefghijklmnopqrstuwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-");
    }
    inline std::string platform()
    {
        if (const auto* wine = wine_version()) return std::string{"os=linux wine="} + wine;
        OSVERSIONINFOW v{};
        v.dwOSVersionInfoSize = sizeof(v);
        const auto f = reinterpret_cast<LONG(WINAPI*)(OSVERSIONINFOW*)>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
        return f && f(&v) == 0 ? "os=windows build=" + std::to_string(v.dwBuildNumber) : "os=?";
    }
    // A controller can keep the game's menus from taking the mouse and keyboard.
    inline std::string gamepads()
    {
        const HMODULE xi = LoadLibraryW(L"xinput1_4.dll");
        const auto f = xi ? reinterpret_cast<DWORD(WINAPI*)(DWORD, XINPUT_STATE*)>(GetProcAddress(xi, "XInputGetState")) : nullptr;
        if (!f) return "pads=?";
        int n = 0;
        XINPUT_STATE s;
        for (DWORD i = 0; i < 4; ++i) if (f(i, &s) == 0) ++n;
        FreeLibrary(xi);
        return "pads=" + std::to_string(n);
    }

    // The zip, and the dumps left out: all unless the player chose to send them (they are not
    // cleaned), or when they would go over the limit.
    inline std::pair<std::string, Lines> build_zip(const fs::path& dir, const Lines& names, bool with_dumps, size_t limit = REPORT_LIMIT)
    {
        std::vector<std::pair<std::string, std::string>> texts;
        std::vector<std::pair<std::string, fs::path>> dumps;
        walk(dir, [&](const fs::path& path, const std::string& rel) {
            const auto l = lower(rel);
            const bool text = [&] { for (const auto* e : {".log", ".txt", ".xml", ".runtime-xml", ".json", ".ini"}) if (l.ends_with(e)) return true; return false; }();
            if (!text) { dumps.emplace_back(rel, path); return; }
            const auto s = stat(path);
            const uint64_t size = s ? s->size : 0;
            const auto data = size <= LOG_TAIL ? read_file(path)
                : read_file(path, 0, LOG_HEAD) + "\n[... " + std::to_string(size - LOG_TAIL) + " bytes left out ...]\n" + read_file(path, size - (LOG_TAIL - LOG_HEAD));
            texts.emplace_back(rel, scrub(clean_utf8(data), names));
        });
        const auto pack = [&](bool all) {
            ZipWriter z;
            for (const auto& [name, data] : texts) z.add(name, data);
            if (all) for (const auto& [name, path] : dumps) z.add(name, read_file(path));
            return z.finish();
        };
        if (with_dumps || dumps.empty())
        {
            auto data = pack(true);
            if (data.size() <= limit || dumps.empty()) return {std::move(data), {}};
        }
        Lines out;
        for (const auto& [name, path] : dumps) out.push_back(name);
        return {pack(false), out};
    }
    inline std::string first_letters(const std::string& s, size_t n) // n code points of UTF-8
    {
        size_t i = 0;
        for (; i < s.size(); ++i) if ((s[i] & 0xC0) != 0x80 && n-- == 0) break;
        return s.substr(0, i);
    }

    // report|<seq>|send|<id>|<now|last|peer>[+dumps]|<names>|<header>|<text>, report|<seq>|dismiss
    // and report|<seq>|names|<a,b> from Lua; answers report|0|sent|failed|disabled.
    class Reporter : public std::enable_shared_from_this<Reporter>
    {
        std::string m_webhook;
        ReportPaths m_p;
        double m_since;
        Mailbox m_events;
        std::mutex m_lock; // what follows: the sending threads use it too
        std::set<std::string> m_done, m_names;
        std::optional<double> m_last_send;
        double m_looked = 0;
        uint64_t m_copied = 0;

        void mark_sent(bool uploaded)
        {
            auto info = read_json(m_p.last / L"info.json");
            if (info.is_null()) return;
            info["sent"] = true;
            info["uploaded"] = info.value("uploaded", false) || uploaded;
            write_whole(m_p.last / L"info.json", info.dump());
        }
        // The runs before go along until each has reached Discord once.
        std::vector<std::pair<size_t, json>> add_previous(const fs::path& dest, size_t skip) const
        {
            std::vector<std::pair<size_t, json>> out;
            for (size_t i = skip; i < m_p.runs.size(); ++i)
            {
                const auto info = read_json(m_p.runs[i] / L"info.json");
                if (info.is_null() || info.value("uploaded", false)) continue;
                copy_tree(m_p.runs[i], dest / P(prev_name(i)));
                out.emplace_back(i, info);
            }
            return out;
        }
        static std::string prev_name(size_t i) { return i ? "prev" + std::to_string(i + 1) : "prev"; }
        void post(const std::string& type, std::string_view body) const { http(L"POST", m_webhook, "CaretakersMultiplayer (https://github.com/Bemno/Caretakers-Multiplayer)", "Content-Type: " + type, body); }
        void write_session()
        {
            json names = json::array();
            { const std::lock_guard lock{m_lock}; for (const auto& n : m_names) names.push_back(n); }
            write_whole(m_p.live / L"session.json", json{{"since", m_since}, {"names", names}}.dump());
        }

        void send(const std::string& id, std::string which, Lines names, const std::string& header, const std::string& text, bool dumps, const std::string& net)
        {
            fs::path waiting;
            try
            {
                if (which == "last" && !is_dir(m_p.last)) which = "now";
                const bool last = which == "last";
                const auto src = last ? m_p.send : m_p.now;
                json info;
                if (last)
                {
                    remove_tree(src);
                    copy_tree(m_p.last, src);
                    info = read_json(m_p.last / L"info.json");
                    if (info.is_null()) info = json::object();
                }
                else info = snapshot(m_p, src, {{m_p.ue4ss_log, "UE4SS.log"}, {m_p.coopsync_log, U(m_p.coopsync_log.filename())}, {m_p.coopnet_log, "coopnet.log"}}, m_since, json::array(), false, now_unix());
                const auto prev = add_previous(src, last ? 1 : 0);
                const auto add = [&](const std::string& n) { if (std::find(names.begin(), names.end(), n) == names.end()) names.push_back(n); };
                { const std::lock_guard lock{m_lock}; for (const auto& n : m_names) add(n); }
                for (const auto& n : info.value("names", json::array())) add(n);
                for (const auto& [i, old] : prev) for (const auto& n : old.value("names", json::array())) add(n);

                const auto [data, dropped] = build_zip(src, names, dumps);
                std::string role = m_p.io_name;
                if (const auto at = header.find("role="); at != std::string::npos)
                {
                    auto end = at + 5;
                    while (end < header.size() && (isalnum(static_cast<unsigned char>(header[end])) || header[end] == '_')) ++end;
                    if (end > at + 5) role = header.substr(at + 5, end - at - 5);
                }
                const auto yes = [](const json& i) { return i.value("crashed", false) ? "yes" : "no"; };
                const auto said = scrub(strip(text), names);
                // Wrong memory accesses in the network part (net_fault.hpp): was it the one that crashed?
                const auto faults = split(read_or(src / L"coopnet.log"), '\n');
                const auto count = std::count_if(faults.begin(), faults.end(), [](const std::string& l) { return l.find(FAULT_WORD) != std::string::npos; });
                auto content = "**Bug report " + id + "** (" + which + ", crash: " + yes(info) + ")\n" + scrub(header, names) + " net=" + net + " part=dll " + (count ? "netfaults=" + std::to_string(count) + " " : "")
                    + environment(m_p) + " " + platform() + " " + gamepads() + "\n> " + (said.empty() ? "(no text)" : said);
                if (!prev.empty())
                {
                    Lines runs;
                    for (const auto& [i, old] : prev) runs.push_back(prev_name(i) + "/ (crash: " + yes(old) + ")");
                    content += std::string{"\nPrevious run"} + (prev.size() > 1 ? "s" : "") + " in " + join(runs, ", ");
                }
                if (!dropped.empty()) content += std::string{"\nLeft out ("} + (dumps ? "too big" : "crash dumps not chosen") + "): " + join(dropped, ", ");
                const auto line = random_hex(32), type = "multipart/form-data; boundary=" + line;
                const auto body = "--" + line + "\r\nContent-Disposition: form-data; name=\"payload_json\"\r\nContent-Type: application/json\r\n\r\n"
                    + json{{"content", first_letters(content, 2000)}, {"allowed_mentions", {{"parse", json::array()}}}}.dump()
                    + "\r\n--" + line + "\r\nContent-Disposition: form-data; name=\"files[0]\"; filename=\"report-" + id + "-" + role + ".zip\"\r\nContent-Type: application/zip\r\n\r\n"
                    + data + "\r\n--" + line + "--\r\n";
                // The game may be closed before it is through: it goes at the next start then.
                make_dirs(m_p.queue);
                write_whole(m_p.queue / P(id), type + "\n" + body);
                waiting = m_p.queue / P(id);
                post(type, body);
                discard(waiting);
                if (last) mark_sent(true);
                for (auto [i, old] : prev)
                {
                    old["sent"] = old["uploaded"] = true;
                    try { write_whole(m_p.runs[i] / L"info.json", old.dump()); } catch (const std::exception&) {}
                }
                log("felrapport " + id + " skickad (" + std::to_string(data.size()) + " byte)");
                m_events.put("report|0|sent|" + id);
            }
            catch (const std::exception& e)
            {
                if (!waiting.empty()) discard(waiting); // the player is told and can send it again
                {
                    const std::lock_guard lock{m_lock};
                    m_done.erase(id);
                    m_last_send.reset();
                }
                log("felrapport " + id + " misslyckades: " + describe(e));
                m_events.put("report|0|failed|" + id + "|" + first_letters(field(describe(e)), 120));
            }
        }
        // One that does not get through (no internet) waits for the next start, a week at most.
        void send_waiting(const Lines& waiting) const
        {
            for (const auto& n : waiting) try
            {
                const auto p = m_p.queue / P(n);
                const auto whole = read_file(p);
                const auto end = whole.find('\n');
                if (n.ends_with(".part") || end == std::string::npos || now_unix() - mtime(p) > KEEP_WAITING) { discard(p); continue; }
                try { post(whole.substr(0, end), std::string_view{whole}.substr(end + 1)); }
                catch (const HttpRefused& e) { if (e.status < 500 && e.status != 429) discard(p); throw; }
                discard(p);
                log("felrapport " + n + " från förra körningen skickad");
            }
            catch (const std::exception& e) { log("felrapport " + n + " från förra körningen misslyckades: " + describe(e)); }
        }

      public:
        static std::string load_webhook(const fs::path& mod)
        {
            auto w = strip(read_or(mod / L"webhook.txt"));
            if (w.empty()) if (wchar_t env[1024]{}; GetEnvironmentVariableW(L"COOPNET_WEBHOOK", env, 1024) - 1u < 1022u) w = utf8(env);
            return w;
        }
        Reporter(std::string webhook, ReportPaths paths, double since) : m_webhook(std::move(webhook)), m_p(std::move(paths)), m_since(since) {}

        // At the start, after the logs were moved aside: the run before this one is put together.
        void begin()
        {
            try
            {
                if (save_last_run(m_p)) log("förra körningens loggar sparade i " + U(m_p.last));
                if (const int n = prune_crashes(m_p)) log(std::to_string(n) + " gamla kraschfiler borttagna (de 2 senaste behålls)");
                make_dirs(m_p.live);
                write_session();
            }
            catch (const std::exception& e) { log("förra körningens loggar gick inte att spara: " + describe(e)); }
            if (m_webhook.empty()) { m_events.put("report|0|disabled"); return; }
            const auto info = read_json(m_p.last / L"info.json");
            if (!info.is_null() && !info.value("sent", false))
                m_events.put(std::string{"report|0|pending|"} + (info.value("crashed", false) ? "1" : "0") + "|" + std::to_string(static_cast<int64_t>(info.value("time", 0.0))));
            if (auto waiting = list_or(m_p.queue); !waiting.empty()) start_thread([self = shared_from_this(), waiting = std::move(waiting)] { self->send_waiting(waiting); });
        }
        // UE4SS.log is written over at the next start: what is new in it goes to live/.
        void keep_log(double now, bool force = false)
        {
            if (!force && now - m_looked < LIVE_EVERY) return;
            m_looked = now;
            const Handle in{open_read(m_p.ue4ss_log)};
            LARGE_INTEGER size{};
            if (!in || !GetFileSizeEx(in.h, &size)) return;
            const auto all = static_cast<uint64_t>(size.QuadPart);
            if (all == m_copied) return;
            if (all < m_copied) m_copied = 0;
            try
            {
                const auto fresh = read_file(m_p.ue4ss_log, m_copied);
                const auto to = m_p.live / L"UE4SS.log";
                const Handle out{CreateFileW(to.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, m_copied ? OPEN_ALWAYS : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)};
                if (!out || !SetFilePointerEx(out.h, {}, nullptr, FILE_END)) return;
                write_all(out.h, fresh, to);
                m_copied += fresh.size();
            }
            catch (const std::exception&) {}
        }
        Lines take_events() { return m_events.take(); }

        void command(const Lines& a, const char* net)
        {
            const auto cmd = arg(a, 0);
            if (cmd == "dismiss") return mark_sent(false);
            if (cmd == "names" && a.size() > 1)
            {
                { const std::lock_guard lock{m_lock}; for (const auto& n : split(a[1], ',')) if (!n.empty()) m_names.insert(n); }
                return write_session();
            }
            if (cmd != "send" || a.size() < 6) return;
            const auto& id = a[1];
            if (id.empty() || id.size() > 40 || !std::all_of(id.begin(), id.end(), [](char c) { return scrubbing::letter(c) || scrubbing::digit(c) || c == '_' || c == '-'; })) return;
            if (m_webhook.empty()) { m_events.put("report|0|disabled"); return; }
            auto which = a[2];
            bool dumps = which.ends_with("+dumps");
            if (dumps) which.resize(which.size() - 6);
            // The other game's request comes with the report it belongs to. Its dumps never go:
            // this player was asked about the logs only.
            const bool peer = which == "peer";
            if (peer) { dumps = false; which = "now"; }
            {
                const std::lock_guard lock{m_lock};
                if (m_done.contains(id)) return;
                const double now = monotonic();
                if (!peer && m_last_send && now - *m_last_send < REPORT_GAP) { m_events.put("report|0|failed|" + id + "|too soon"); return; }
                m_done.insert(id);
                if (!peer) m_last_send = now;
            }
            Lines names;
            for (const auto& n : split(a[3], ',')) if (!n.empty()) names.push_back(n);
            start_thread([self = shared_from_this(), id, which, names, header = a[4], text = join({a.begin() + 5, a.end()}, "|"), dumps, net = std::string{net}] {
                self->send(id, which, names, header, text, dumps, net);
            });
        }
    };
} // namespace coopsync::net
