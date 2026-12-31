// Which multiplayer world a save holds, so both players can keep the same one. Port of
// coopnet/worlds.py, which says how; varldar.json is shared with it.
#pragma once

#include "net_saves.hpp"

namespace coopsync::net
{
    inline std::string file_hash(const fs::path& p) { return hash_file(p, BCRYPT_SHA1_ALGORITHM).substr(0, 12); }
    inline std::string origin(const std::string& n) { return auto_name(n) ? n.substr(5, n.size() - 21) : n; }

    class Worlds
    {
        static constexpr size_t HISTORY = 500, PARENTS = 10;
        Saves& m_s;
        fs::path m_path;
        std::optional<std::pair<std::string, std::string>> m_loading; // (world, hash) the host loaded, until its next save

        json load() const
        {
            try
            {
                auto d = json::parse(read_file(m_path));
                if (d.at("worlds").is_object() && d.at("others").is_array() && !d.at("machine").get<std::string>().empty()) return d;
            }
            catch (const std::exception&) {}
            return {{"machine", random_hex(32)}, {"worlds", json::object()}, {"others", json::array()}};
        }
        void save(const json& d) const { write_whole(m_path, d.dump()); }
        static std::string key(const json& worlds, const std::string& name)
        {
            for (const auto& [k, v] : worlds.items()) if (lower(k) == lower(name)) return k;
            return "";
        }
        fs::path file(const std::string& name) const { return m_s.cur() / P(name + ".sav"); }
        static void drop_other(json& d, const std::string& name)
        {
            json left = json::array();
            for (const auto& n : d["others"]) if (lower(n.get<std::string>()) != lower(name)) left.push_back(n);
            d["others"] = left;
        }
        static json parents(const std::string& id, const json& above)
        {
            json out = json::array({id});
            if (above.contains("from")) for (const auto& f : above["from"]) if (out.size() < PARENTS) out.push_back(f);
            return out;
        }
        std::string free_name(const json& d, const std::string& wanted) const
        {
            std::set<std::string> used;
            for (const auto& [n, t] : m_s.worlds()) used.insert(lower(n));
            for (const auto& [k, w] : d["worlds"].items()) used.insert(lower(k));
            if (!used.contains(lower(wanted))) return wanted;
            for (int i = 1; i <= 10; ++i) if (!used.contains("slot" + std::to_string(i))) return "Slot" + std::to_string(i);
            for (int i = 2;; ++i) if (const auto n = wanted + "-" + std::to_string(i); !used.contains(lower(n))) return n;
        }
        // The world here played on without the host gets a name of its own, with its autosaves.
        std::string set_aside(json& d, const std::string& was_key) const
        {
            const auto base = was_key + "-kept-" + stamp("%Y%m%d-%H%M");
            auto kept = base;
            for (int n = 2; present(file(kept)); ++n) kept = base + "-" + std::to_string(n);
            std::map<std::string, std::string> names;
            for (const auto& [name, t] : m_s.worlds())
                if (lower(origin(name)) == lower(was_key)) names[name] = lower(name) == lower(was_key) ? kept : "Auto-" + kept + name.substr(name.size() - 16);
            for (const auto& [from, to] : names) if (!MoveFileExW(file(from).c_str(), file(to).c_str(), 0)) fail_win(file(from));
            for (auto& n : d["others"]) if (const auto i = names.find(n.get<std::string>()); i != names.end()) n = i->second;
            const json was = d["worlds"][was_key];
            d["worlds"][kept] = {{"id", random_hex(32)}, {"history", was["history"]}, {"from", parents(was["id"], was)}};
            return kept;
        }

      public:
        struct Row { std::string name; double time; std::string id, role; Lines from; };
        struct Accepted { std::string name, how, kept; };

        explicit Worlds(Saves& s) : m_s(s), m_path(s.store / L"varldar.json") {}

        std::string machine() const
        {
            const auto d = load();
            if (!present(m_path)) save(d);
            wchar_t host[256]{};
            DWORD n = 256;
            GetComputerNameExW(ComputerNameDnsHostname, host, &n);
            return sha1(d["machine"].get<std::string>() + utf8(host)).substr(0, 12);
        }
        std::vector<Row> listing() const
        {
            const auto d = load();
            std::set<std::string> others;
            for (const auto& n : d["others"]) others.insert(lower(n.get<std::string>()));
            std::vector<Row> out;
            for (const auto& [name, t] : m_s.all_worlds())
            {
                Row r{name, t, "", others.contains(lower(name)) ? "guest" : "host", {}};
                if (const auto k = key(d["worlds"], origin(name)); !k.empty())
                {
                    const auto& w = d["worlds"][k];
                    r.id = w["id"];
                    if (w.contains("from")) r.from = w["from"].get<Lines>();
                }
                out.push_back(std::move(r));
            }
            return out;
        }
        void loaded(const std::string& name) { m_loading = {origin(name), file_hash(file(name))}; }
        json saved(const std::string& name, bool own, bool fresh, const std::string& parent)
        {
            const Moving busy;
            const auto h = file_hash(file(name));
            auto d = load();
            auto& worlds = d["worlds"];
            const auto base = origin(name);
            auto k = key(worlds, base);
            if (k.empty() || fresh)
            {
                json above = json::object();
                for (const auto& [n, w] : worlds.items()) if (w["id"] == parent) { above = w; break; }
                if (!k.empty()) worlds.erase(k);
                k = base;
                worlds[k] = {{"id", random_hex(32)}, {"history", json::array()}, {"from", parent.empty() ? json::array() : parents(parent, above)}};
            }
            auto& w = worlds[k];
            auto history = w["history"].get<Lines>();
            const auto loading = std::exchange(m_loading, {});
            if (loading && !fresh && lower(loading->first) == lower(base))
            {
                const auto at = std::find(history.begin(), history.end(), loading->second);
                if (at != history.end()) history.erase(at + 1, history.end());
                else history = {loading->second};
            }
            if (const auto at = std::find(history.begin(), history.end(), h); at != history.end()) history.erase(at);
            history.push_back(h);
            if (history.size() > HISTORY) history.erase(history.begin(), history.end() - HISTORY);
            w["history"] = history;
            drop_other(d, name);
            if (!own) d["others"].push_back(name);
            save(d);
            const auto s = stat(file(name));
            if (!s) fail_win(file(name));
            return {{"id", w["id"]}, {"name", k}, {"hash", h}, {"history", history}, {"from", w.contains("from") ? w["from"] : json::array()},
                    {"time", static_cast<int64_t>(s->mtime)}, {"machine", machine()}};
        }
        void renamed(const std::string& from, const std::string& to) const
        {
            auto d = load();
            if (const auto k = key(d["worlds"], from); !k.empty()) { const json w = d["worlds"][k]; d["worlds"].erase(k); d["worlds"][to] = w; }
            for (auto& n : d["others"]) if (lower(n.get<std::string>()) == lower(from)) n = to;
            save(d);
        }
        void removed(const std::string& name) const
        {
            auto d = load();
            if (const auto k = key(d["worlds"], name); !k.empty()) d["worlds"].erase(k);
            drop_other(d, name);
            save(d);
        }
        Accepted accept(const json& info, const std::string& data) const
        {
            const Moving busy;
            const auto hash = info["hash"].get<std::string>(), wanted = info["name"].get<std::string>();
            if (sha1(data).substr(0, 12) != hash) throw std::invalid_argument("kopian stämmer inte med värdens");
            m_s.path(wanted);
            auto d = load();
            std::set<std::string> there;
            for (const auto& [n, t] : m_s.worlds()) there.insert(lower(origin(n)));
            std::string name;
            json left = json::object();
            for (const auto& [k, w] : d["worlds"].items())
            {
                if (!there.contains(lower(k))) continue;
                left[k] = w;
                if (name.empty() && w["id"] == info["id"]) name = k;
            }
            d["worlds"] = left;
            Accepted out{name, "same", ""};
            if (name.empty()) { name = free_name(d, wanted); out = {name, "new", ""}; }
            else
            {
                const auto history = d["worlds"][name]["history"].get<Lines>(), theirs = info["history"].get<Lines>();
                std::set<std::string> here;
                if (!history.empty()) here.insert(history.back());
                if (is_file(file(name))) here.insert(file_hash(file(name)));
                const bool behind = std::all_of(here.begin(), here.end(), [&](const auto& h) { return std::find(theirs.begin(), theirs.end(), h) != theirs.end(); });
                if (!behind)
                {
                    if (std::find(history.begin(), history.end(), hash) != history.end()) return {name, "ahead", ""};
                    out.kept = set_aside(d, name);
                }
            }
            write_whole(file(name), data, static_cast<double>(info["time"].get<int64_t>()));
            d["worlds"][name] = {{"id", info["id"]}, {"history", info["history"]}, {"from", info.contains("from") ? info["from"] : json::array()}};
            drop_other(d, name);
            d["others"].push_back(name);
            save(d);
            return out;
        }

        // Values nested deep would overflow the stack when they are copied, and that ends the game.
        static json header(const std::string& text)
        {
            if (text.size() > 65536) throw std::invalid_argument("ogiltig världsuppgift");
            return json::parse(text, [](int depth, json::parse_event_t, json&) { return depth < 8 ? true : throw std::invalid_argument("ogiltig världsuppgift"); });
        }
        // What the other player sent, before any of it is used.
        static json check(const json& i)
        {
            const auto text = [](const json& v, size_t n) { return v.is_string() && hex(v.get_ref<const std::string&>(), n); };
            const auto list = [&](const json& v, size_t most, size_t n) { return v.is_array() && v.size() <= most && std::all_of(v.begin(), v.end(), [&](const json& x) { return text(x, n); }); };
            const bool ok = i.is_object() && text(i.value("id", json{}), 32) && text(i.value("hash", json{}), 12) && i.value("name", json{}).is_string()
                && i.value("time", json{}).is_number_integer() && i["time"].get<int64_t>() > 0 && i["time"].get<int64_t>() < 1ll << 33
                && list(i.value("history", json{}), HISTORY, 12) && list(i.value("from", json::array()), PARENTS, 32);
            if (ok)
            {
                const auto& n = i["name"].get_ref<const std::string&>();
                if (!n.empty() && wide(n).size() <= 100 && n.find('|') == std::string::npos && !auto_name(n) && lower(n) != "_klient") return i;
            }
            throw std::invalid_argument("ogiltig världsuppgift");
        }
    };
} // namespace coopsync::net
