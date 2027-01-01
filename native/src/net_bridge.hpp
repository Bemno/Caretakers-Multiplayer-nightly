// The loop between the mod and the other player: where each line goes. Port of Bridge in
// coopnet.py and of copies.py; the lines are the same on both sides.
#pragma once

#include "net_input.hpp"
#include "net_lan.hpp"
#include "net_modpack.hpp"
#include "net_report.hpp"
#include "net_steam.hpp"
#include "net_transfer.hpp"
#include "net_update.hpp"
#include "net_worlds.hpp"

namespace coopsync::net
{
    constexpr double GUARD_EVERY = 2.0, KEYS_EVERY = 0.01;
    constexpr double LEAVE_WAIT = 60.0; // s at most that the last copy of the world may hold the session open
    constexpr size_t CHUNKS_PER_LOOP = 200;
    inline const std::string COPY_NAME = "_kopia.sav", MOD_PREFIX = "coopmods", MOD_STAGE = "coopmods.zip";

    class Bridge
    {
        // The host's world on the guest's computer too (copies.py says how).
        static constexpr size_t SLOWLY = 16; // chunks in flight while they play
        static constexpr double ASK_EVERY = 2.0, QUIET = 10.0;
        static constexpr int ASKS = 10;

        std::unique_ptr<Link> m_link;
        std::unique_ptr<LanLink> m_lan;
        Link* m_game;
        fs::path m_mods;
        Receiver m_rx, m_rx_copy;
        std::optional<Receiver> m_rx_mods; // made by modpack|want, after the click
        std::optional<fs::path> m_mod_received;
        Saves m_saves;
        Worlds m_worlds;
        bool m_guarding = false, m_unsettled = false, m_mouse_was = false;
        double m_last_guard = 0, m_last_keys = 0;
        std::vector<Outgoing> m_outgoing;
        std::optional<double> m_leave_by; // the session is over, but a copy of the world is on its way
        std::map<std::string, size_t> m_reported;
        Typing m_typing;
        Social m_social;
        Lines m_out; // for Lua

        json m_info;            // host: the last save
        fs::path m_path;
        bool m_wanted = false, m_headers_only = false;
        std::string m_ask;      // guest: the hash of the world it joined, until answered
        int m_asks = 0;
        double m_asked_at = 0, m_heard = 0;
        fs::path m_client;
        bool m_has_host = false, m_got_last = false; // guest: a host that sends copies
        std::string m_tid;
        std::set<std::string> m_old_tids;

        void tell(std::string line) { m_out.push_back(std::move(line)); }
        void tell(Lines lines) { for (auto& l : lines) m_out.push_back(std::move(l)); }

        // --- copies
        void drop_copies() { std::erase_if(m_outgoing, [](const Outgoing& o) { return o.name == COPY_NAME; }); }
        void reset_copies()
        {
            drop_copies();
            m_info = nullptr;
            m_path.clear();
            m_wanted = m_headers_only = m_has_host = m_got_last = false;
            m_ask.clear();
            m_asks = 0;
            m_asked_at = m_heard = 0;
            m_client.clear();
            m_tid.clear();
            m_old_tids.clear();
            m_rx_copy.clear();
        }
        static std::string id_line(const json& info)
        {
            return "save|0|worldid|" + info["id"].get<std::string>() + "|" + (info.contains("from") ? join(info["from"].get<Lines>(), ",") : "");
        }
        std::string copy_saved(const std::string& name, bool own, bool fresh, const std::string& parent)
        {
            const json was = m_info;
            m_info = m_worlds.saved(name, own, fresh, parent);
            // The save made for a joining guest is reported twice: when written and when sent.
            if (!was.is_null() && was["id"] == m_info["id"] && was["hash"] == m_info["hash"]) return id_line(m_info);
            m_path = m_saves.cur() / P(name + ".sav");
            if (m_wanted) send_copy(false);
            return id_line(m_info);
        }
        void send_copy(bool header_only)
        {
            const auto data = header_only || m_headers_only ? std::string{} : read_file(m_path);
            // A newer save replaces one still on its way.
            drop_copies();
            m_outgoing.emplace_back(m_info.dump() + "\n" + data, COPY_NAME);
        }
        void copy_asked(const std::string& line)
        {
            const auto p = split(line, '|');
            if (p.size() != 4) throw std::invalid_argument("copyask");
            if (m_info.is_null()) return;
            m_wanted = true;
            m_headers_only = p[3] == m_info["machine"].get<std::string>();
            send_copy(p[2] == m_info["hash"].get<std::string>());
        }
        void feed_copy(const Chunk& c, double now)
        {
            if (m_old_tids.contains(c.tid)) return;
            if (c.tid != m_tid)
            {
                m_rx_copy.clear();
                if (!m_tid.empty()) m_old_tids.insert(m_tid);
                m_tid = c.tid;
            }
            m_heard = now;
            const auto done = m_rx_copy.feed(c);
            if (!done) return;
            m_old_tids.insert(c.tid);
            try
            {
                const auto whole = read_file(*done);
                discard(*done);
                const auto end = whole.find('\n');
                const auto info = Worlds::check(Worlds::header(whole.substr(0, end)));
                const auto data = end == std::string::npos ? std::string{} : whole.substr(end + 1);
                m_ask.clear();
                m_has_host = m_got_last = true;
                tell(id_line(info));
                if (info.value("machine", "") == m_worlds.machine()) return;
                const auto got = m_worlds.accept(info, data.empty() ? read_file(m_client) : data);
                log("värdens värld " + info["name"].get<std::string>() + " sparad här som " + got.name + " (" + got.how + ", undanlagd " + got.kept + ")");
                tell("save|0|copied|" + got.name + "|" + got.how + "|" + got.kept);
            }
            catch (const std::exception& e)
            {
                discard(*done);
                log("kopian av världen togs inte emot: " + describe(e));
            }
        }
        bool copies_busy(double now) const // a copy still on its way when the session ends
        {
            const bool sending = std::any_of(m_outgoing.begin(), m_outgoing.end(), [](const Outgoing& o) { return o.name == COPY_NAME && !o.done(); });
            return (sending || (m_has_host && !m_got_last)) && now - m_heard < QUIET;
        }

        // --- the session
        void leave()
        {
            m_leave_by.reset();
            reset_copies();
            if (m_lan) m_lan->leave();
            m_link->clear_peer(); // Steam's is whoever comes next; the bench's UDP peer is fixed
            m_game = m_link.get();
        }
        void leave_when_done(double now) { if (m_leave_by && (now >= *m_leave_by || !copies_busy(now))) leave(); }

        // --- steam|<seq>|<cmd>|... from Lua
        void control(const Lines& a)
        {
            const auto& cmd = a.at(0);
            auto* steam = dynamic_cast<SteamLink*>(m_link.get());
            if ((cmd == "join" || cmd == "lanhost") && m_leave_by) leave();
            if (cmd == "lanip") return tell("steam|0|lanip|" + join(lan_addresses(), ","));
            if (cmd == "cliptext") { clip_write(arg(a, 1)); return tell("steam|0|clipped|" + arg(a, 1)); }
            if (cmd == "joinid") { const auto id = parse_id(arg(a, 1)); return tell(id.empty() ? "steam|0|joinbad" : "steam|0|joinid|" + id); }
            if (cmd == "lanhost" && m_lan) { m_lan->host(arg(a, 1), arg(a, 2), arg(a, 3)); m_game = m_lan.get(); return; }
            if (cmd == "join" && arg(a, 1).starts_with("lan:") && m_lan) { m_lan->join(a[1].substr(4)); m_game = m_lan.get(); return; }
            if (cmd == "leave")
            {
                const double now = monotonic();
                m_heard = now;
                m_got_last = false;
                m_leave_by = now + LEAVE_WAIT;
                return leave_when_done(now);
            }
            if (cmd == "join" && m_lan && m_game == m_lan.get()) m_game = m_link.get();
            if (cmd == "approved" || cmd == "state" || cmd == "ask" || cmd == "qsend")
            {
                auto [mail, lines] = m_social.command(a);
                for (const auto& [to, data] : mail) m_link->send_q(to, data);
                return tell(std::move(lines));
            }
            if (cmd == "whoami") return tell(m_link->hello_lines());
            if (cmd == "resolve") return tell("steam|0|resolved|" + parse_id(arg(a, 1)) + "|" + arg(a, 1));
            if (cmd == "clipid") { clip_write(m_link->my_id); return tell("steam|0|clippedid|" + m_link->my_id); }
            if (cmd == "presence") { if (steam) steam->presence(arg(a, 1), arg(a, 2)); return; }
            if (cmd == "name") return tell("steam|0|name|" + a.at(1) + "|" + (steam ? field(steam->name(number<uint64_t>(a[1]))) : ""));
            if (cmd == "clip") { const auto code = steam ? encode_code(steam->me()) : ""; clip_write(code); return tell("steam|0|clipped|" + code); }
            if (cmd == "readclip") { const auto id = decode_code(clip_read()); return tell(id ? "steam|0|clipcode|" + std::to_string(*id) : "steam|0|clipbad"); }
            if (!steam) return tell("steam|0|error|" + cmd + " kräver Steam");
            if (cmd == "friends") { tell(steam->friends()); return tell("steam|0|friendsdone"); }
            if (cmd == "invite") return tell("steam|0|invited|" + a.at(1) + "|" + (steam->invite(number<uint64_t>(a[1])) ? "1" : "0"));
            if (cmd == "join") return steam->join(number<uint64_t>(a.at(1)));
            if (cmd == "status") { for (const auto& id : split(a.at(1), ',')) if (!id.empty()) tell(steam->status(number<uint64_t>(id))); return; }
            tell("steam|0|error|okänt kommando " + cmd);
        }

        // --- save|<seq>|<cmd>|... from Lua
        void save_command(const Lines& a)
        {
            const auto& cmd = a.at(0);
            if (cmd == "list")
            {
                for (const auto& w : m_worlds.listing())
                    tell("save|0|world|" + w.name + "|" + std::to_string(static_cast<int64_t>(w.time)) + "|" + w.id + "|" + w.role + "|" + join(w.from, ","));
                return tell("save|0|listdone");
            }
            if (cmd == "copy")
            {
                // save|copy|<world>|<1: our own player is in it>|<1: the slot held another world>|<id of the world it was saved from>
                try { return tell(copy_saved(a.at(1), a.at(2) == "1", a.at(3) == "1", arg(a, 4))); }
                catch (const fs::filesystem_error& e) { return log(a[1] + " gick inte att läsa för kopian: " + describe(e)); }
            }
            if (cmd == "loaded")
            {
                try { return m_worlds.loaded(a.at(1)); }
                catch (const fs::filesystem_error& e) { return log(a[1] + " gick inte att läsa: " + describe(e)); }
            }
            if (cmd == "splist")
            {
                for (const auto& [n, t] : m_saves.sp_slots()) tell("save|0|sp|" + std::to_string(n) + "|" + std::to_string(static_cast<int64_t>(t)));
                return tell("save|0|spdone");
            }
            if (cmd == "guard")
            {
                m_guarding = a.at(1) == "on";
                if (m_guarding)
                {
                    if (m_leave_by) leave();
                    try { m_saves.guard_on(); }
                    catch (const std::exception& e)
                    {
                        m_guarding = false;
                        log("vakten kunde inte slås på: " + describe(e));
                        const int code = error_code(e);
                        return tell(std::string{"save|0|guardfail|"} + (code == ERROR_DISK_FULL || code == ERROR_HANDLE_DISK_FULL ? "disk" : "other") + "|" + field(describe(e)));
                    }
                }
                else
                {
                    // Held by an antivirus or the game: check_guard goes on with it.
                    try { m_saves.guard_end(); } catch (const std::exception& e) { m_unsettled = true; log("vakten är inte klar: " + describe(e)); }
                }
                return tell("save|0|guard|" + a[1]);
            }
            try
            {
                if (cmd == "import") return tell("save|0|imported|" + m_saves.import_slot(number<int>(a.at(1))));
                if (cmd == "delete") { m_saves.remove(a.at(1)); m_worlds.removed(a[1]); return tell("save|0|deleted|" + a[1]); }
                if (cmd == "prune")
                {
                    const auto gone = m_saves.prune_autosaves(number<size_t>(a.at(1)));
                    for (const auto& n : gone) m_worlds.removed(n);
                    for (const auto& n : gone) tell("save|0|pruned|" + n);
                    return;
                }
                if (cmd == "rename")
                {
                    const auto to = strip(a.at(2));
                    m_saves.rename(a[1], to);
                    m_worlds.renamed(a[1], to);
                    return tell("save|0|renamed|" + a[1] + "|" + to);
                }
            }
            catch (const std::exception& e) { return tell("save|0|error|" + field(describe(e))); }
            tell("save|0|error|okänt kommando " + cmd);
        }

        // --- modpack|<seq>|<cmd>|... from Lua; a guest says modpack|want first
        void mod_command(const Lines& a)
        {
            const auto cmd = arg(a, 0);
            const auto names = [&] { Lines out; for (auto& n : split(arg(a, 1), ',')) if (!n.empty()) out.push_back(n); return out; };
            try
            {
                if (cmd == "manifest") return tell("modpack|0|manifest|" + modpack::manifest(m_mods));
                if (cmd == "want")
                {
                    // Only from here on may a pack arrive; before this it is dropped.
                    m_rx_mods.emplace(m_mods / L".coop-download");
                    log("mod pack accepted");
                    return tell("modpack|0|wanted");
                }
                if (cmd == "pack")
                {
                    const auto [data, total] = modpack::pack(m_mods, names());
                    m_outgoing.emplace_back(data, MOD_STAGE);
                    log("skickar modpack " + std::to_string(total) + " bytes");
                    return tell("modpack|0|packed|" + sha256(data).substr(0, 16) + "|" + std::to_string(total));
                }
                if (cmd == "install")
                {
                    if (!m_mod_received) return tell("modpack|0|error|no pack received");
                    const auto zip = *std::exchange(m_mod_received, {});
                    m_rx_mods.reset();
                    const auto done = modpack::install(m_mods, zip, arg(a, 1));
                    log("installerade moddar " + join(done, ","));
                    return tell("modpack|0|installed|" + std::to_string(done.size()) + "|" + join(done, ","));
                }
                if (cmd == "list") return tell("modpack|0|list|" + modpack::encode_catalog(m_mods));
                if (cmd == "apply")
                {
                    const auto changed = join(modpack::set_enabled(m_mods, names()), ",");
                    log("moddar på/av ändrade: " + changed);
                    return tell("modpack|0|applied|" + changed);
                }
            }
            catch (const std::exception& e) { return tell("modpack|0|error|" + field(describe(e))); }
            tell("modpack|0|error|unknown command " + cmd);
        }

        // --- from the other player
        void from_peer(const std::string& pkt)
        {
            if (pkt.starts_with("file|"))
            {
                const auto c = parse_chunk(pkt);
                if (!c) throw std::invalid_argument("bad chunk");
                const bool mods = lower(c->name).starts_with(MOD_PREFIX);
                m_game->send("fileack|" + c->tid + "|" + std::to_string(c->i));
                if (c->name == COPY_NAME) return feed_copy(*c, monotonic());
                // No yes from the guest: acknowledge so the host stops resending, and write nothing.
                if (mods && !m_rx_mods) return;
                auto& rx = mods ? *m_rx_mods : m_rx;
                if (const auto done = rx.feed(*c))
                {
                    // Chunks sent again after the pack was whole finish it again.
                    if (mods && m_mod_received == done) return;
                    m_reported.erase(c->tid);
                    if (mods)
                    {
                        m_mod_received = done;
                        log("mod pack received in " + U(*done));
                        return tell("modpack|0|received|" + U(*done) + "|" + std::to_string(c->n));
                    }
                    if (done->filename() == L"_klient.sav")
                    {
                        m_client = *done;
                        m_ask = file_hash(*done);
                        m_asks = 0;
                        m_asked_at = 0;
                    }
                    log("tog emot " + U(*done));
                    return tell("savefile|0|" + U(*done));
                }
                if (const auto got = rx.progress(c->tid))
                {
                    const size_t step = got->first / std::max<size_t>(1, got->second / 20);
                    const auto was = m_reported.find(c->tid);
                    if (was != m_reported.end() && was->second == step) return;
                    m_reported[c->tid] = step;
                    tell(std::string{mods ? "modpack|0|progress" : "fileprogress|0"} + "|" + std::to_string(got->first) + "|" + std::to_string(got->second));
                }
                return;
            }
            if (pkt.starts_with("fileack|"))
            {
                const auto p = split(pkt, '|');
                if (p.size() != 3) throw std::invalid_argument("fileack");
                for (auto& o : m_outgoing)
                {
                    if (o.tid != p[1]) continue;
                    o.ack(number<size_t>(p[2]));
                    if (o.name == COPY_NAME) m_heard = monotonic();
                }
                return;
            }
            if (pkt.starts_with("copyask|")) return copy_asked(pkt);
            if (m_leave_by) return;
            if (pkt.starts_with("hello|")) m_wanted = false; // until this guest asks
            if (pkt.find_first_of("\r\n") != std::string::npos) return log("rad med radbrytning från nätet kastad: " + field(clean_utf8(pkt.substr(0, 60))));
            tell(pkt);
            ++received;
        }
        void pump_files(double now)
        {
            size_t budget = CHUNKS_PER_LOOP;
            for (size_t i = 0; i < m_outgoing.size();)
            {
                auto& o = m_outgoing[i];
                if (o.done())
                {
                    m_reported.erase(o.tid);
                    if (o.name != COPY_NAME) tell("filesent|0|" + o.name);
                    m_outgoing.erase(m_outgoing.begin() + static_cast<ptrdiff_t>(i));
                    continue;
                }
                if (o.name == COPY_NAME) o.window = m_leave_by ? IN_FLIGHT : SLOWLY;
                if (!budget) return;
                budget -= o.pump(now, budget, [&](const std::string& line) { m_game->send(line); });
                ++i;
            }
        }
        void check_guard(double now)
        {
            if (now - m_last_guard < GUARD_EVERY) return;
            m_last_guard = now;
            if (!m_guarding)
            {
                if (m_unsettled) { m_saves.recover_leftover(); m_unsettled = m_saves.left_over(); }
                return;
            }
            Lines touched;
            // The game may still be writing; the next check gets it.
            try { touched = m_saves.guard_check(); }
            catch (const std::exception& e) { return log("vakt väntar: " + describe(e)); }
            if (touched.empty()) return;
            log("vakten återställde " + join(touched, ", "));
            tell("save|0|guarded|" + std::to_string(touched.size()));
        }

      public:
        uint64_t sent = 0, received = 0;
        std::function<bool()> mouse_down = left_mouse_down;
        std::shared_ptr<Reporter> reporter;
        std::shared_ptr<Updater> updater;

        Bridge(const fs::path& io, std::unique_ptr<Link> link, const fs::path& savedir, std::unique_ptr<LanLink> lan)
            : m_link(std::move(link)), m_lan(std::move(lan)), m_game(m_link.get()),
              m_mods(io.parent_path().parent_path().parent_path()), // ue4ss/Mods/CoopSync/io/<name>
              m_rx(savedir), m_rx_copy(savedir.parent_path().parent_path() / L"CoopWorlds" / L".kopia"), m_saves(savedir), m_worlds(m_saves)
        {
            make_dirs(savedir);
            m_unsettled = m_saves.left_over();
            tell(m_link->hello_lines());
        }
        // After many memory faults: the connection, the save guard and what the mod has said go on
        // here, what was under way starts over. Only let_go may be called on `was` after this.
        explicit Bridge(Bridge& was)
            : m_link(std::move(was.m_link)), m_lan(std::move(was.m_lan)), m_game(was.m_game), m_mods(was.m_mods),
              m_rx(was.m_saves.coop), m_rx_copy(was.m_saves.store / L".kopia"), m_saves(was.m_saves.coop), m_worlds(m_saves),
              m_guarding(was.m_guarding), m_unsettled(was.m_unsettled), m_leave_by(was.m_leave_by), m_social(was.m_social),
              m_wanted(was.m_wanted), m_headers_only(was.m_headers_only), m_client(was.m_client), m_has_host(was.m_has_host),
              sent(was.sent), received(was.received), mouse_down(was.mouse_down), reporter(was.reporter), updater(was.updater)
        {
            m_saves.in_session = was.m_saves.in_session;
            m_typing.set(was.m_typing.on);
            if (std::any_of(was.m_outgoing.begin(), was.m_outgoing.end(), [](const Outgoing& o) { return o.name != COPY_NAME; })) tell("fileerror|0|network part started over");
        }
        // The ports and Steam's callbacks, for the coopnet.exe that takes over.
        void let_go() { m_link.reset(); m_lan.reset(); }
        const char* transport() const { return m_game->kind(); }

        void from_lua(const std::string& line)
        {
            const auto args = [&] { auto p = split(line, '|'); p.erase(p.begin(), p.begin() + static_cast<ptrdiff_t>(std::min<size_t>(2, p.size()))); return p; };
            if (line.starts_with("update|")) { if (updater) updater->command(args()); return; }
#ifdef NET_FAULT_TEST
            if (line.starts_with("fault|")) return make_fault(arg(args(), 0));
#endif
            if (line.starts_with("typing|")) return m_typing.set(line.ends_with("|1"));
            if (line.starts_with("report|")) { if (reporter) reporter->command(args(), transport()); return; }
            if (line.starts_with("save|")) return save_command(args());
            if (line.starts_with("steam|")) return control(args());
            if (line.starts_with("modpack|")) return mod_command(args());
            if (line.starts_with("sendfile|"))
            {
                const auto p = split(line, '|', 4);
                try
                {
                    m_outgoing.emplace_back(read_file(P(p.at(2))), p.at(3));
                    log("skickar " + p[2] + " som " + p[3]);
                }
                catch (const fs::filesystem_error& e) { tell("fileerror|0|" + field(describe(e))); }
                return;
            }
            m_game->send(line, !line.starts_with("pos|"));
            ++sent;
        }
        // One round: the mod's lines out, the other player's in.
        void step(double now, const Lines& from_mod)
        {
            for (const auto& line : from_mod)
            {
                try { from_lua(line); }
                catch (const std::exception& e) { count_fault(e); log("rad från moden hoppades över (" + describe(e) + "): " + field(clean_utf8(line.substr(0, 80)))); }
                mend_stack();
            }
            if (m_game != m_link.get()) m_link->receive(); // Steam's channel 0 is drained, not used
            for (const auto& pkt : m_game->receive())
            {
                try { from_peer(pkt); }
                catch (const std::exception& e) { count_fault(e); log("rad från nätet hoppades över (" + describe(e) + "): " + field(clean_utf8(pkt.substr(0, 60)))); }
                mend_stack();
            }
            if (!m_ask.empty() && m_asks < ASKS && now - m_asked_at >= ASK_EVERY)
            {
                ++m_asks;
                m_asked_at = now;
                m_game->send("copyask|1|" + m_ask + "|" + m_worlds.machine());
            }
            for (const auto& [from, data] : m_link->receive_q())
            {
                auto [mail, lines] = m_social.incoming(from, data, m_game->peer_id());
                for (const auto& [to, reply] : mail) m_link->send_q(to, reply);
                tell(std::move(lines));
            }
            pump_files(now);
            leave_when_done(now);
            check_guard(now);
            if (const bool down = mouse_down(); down != m_mouse_was)
            {
                m_mouse_was = down;
                tell(down ? "mouse|0|1" : "mouse|0|0");
            }
            if (m_typing.on && now - m_last_keys >= KEYS_EVERY)
            {
                m_last_keys = now;
                for (const auto cp : m_typing.poll()) tell("key|0|" + std::to_string(cp));
            }
            tell(m_link->take_events());
            if (updater) tell(updater->take_events());
            if (reporter) tell(reporter->take_events());
            if (m_lan) { m_lan->tick(); tell(m_lan->take_events()); }
            m_link->tick();
        }
        Lines take_lua() { return std::exchange(m_out, {}); }
        bool guarding() const { return m_guarding; }
        bool unsettled() const { return m_unsettled; }
    };
} // namespace coopsync::net
