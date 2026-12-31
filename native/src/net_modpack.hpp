// The host's mods to the guest, and mods switched on and off. Port of coopnet/modpack.py, which
// says why; fingerprints must come out the same as there, or both sides call each other different.
#pragma once

#include "net_saves.hpp"
#include "net_zip.hpp"

namespace coopsync::net::modpack
{
    inline const std::set<std::string> SKIP{"CoopSync", "shared"};
    inline const std::set<std::string> HIDDEN{"BPML_GenericFunctions", "BPModLoaderMod", "CheatManagerEnablerMod", "ConsoleCommandsMod",
                                              "ConsoleEnablerMod", "CoopProbe", "Keybinds", "LineTraceMod", "SplitScreenMod", "jsbLuaProfilerMod"};
    constexpr uint64_t MAX_PACKED = 64ull << 20, MAX_UNPACKED = 256ull << 20;

    struct Entry { std::string name; bool on; std::string version; };

    inline Lines text_lines(const std::string& s) // as str.splitlines for files: \n, \r\n, \r
    {
        auto out = split(replaced(replaced(s, "\r\n", "\n"), "\r", "\n"), '\n');
        if (!out.empty() && out.back().empty()) out.pop_back();
        return out;
    }
    inline std::set<std::string> enabled_in_manager(const fs::path& mods)
    {
        std::set<std::string> out;
        for (const auto& line : text_lines(read_or(mods / L"mods.txt")))
        {
            const auto at = line.find(':');
            if (at != std::string::npos && strip(line.substr(at + 1)).starts_with("1")) out.insert(strip(line.substr(0, at)));
        }
        return out;
    }
    inline Lines mod_dirs(const fs::path& mods)
    {
        Lines out;
        const auto listed = enabled_in_manager(mods);
        for (const auto& n : list_or(mods))
            if (!SKIP.contains(n) && n[0] != '.' && is_dir(mods / P(n)) && (present(mods / P(n) / L"enabled.txt") || listed.contains(n))) out.push_back(n);
        return out;
    }
    inline std::string content_id(const fs::path& mods, const std::string& name)
    {
        fs::path at = fs::absolute(mods);
        while (lower(U(at.filename())) != "binaries")
        {
            if (at == at.parent_path() || at.empty()) return "";
            at = at.parent_path();
        }
        Lines found;
        walk(at.parent_path() / L"Mods" / P(name), [&](const fs::path& full, const std::string& rel) {
            const auto l = lower(rel);
            if (!l.ends_with(".pak") && !l.ends_with(".ucas") && !l.ends_with(".utoc")) return;
            const auto s = stat(full);
            found.push_back(l + ":" + (s ? std::to_string(s->size) : "-1"));
        });
        if (found.empty()) return "";
        std::sort(found.begin(), found.end());
        const auto text = join(found, "\n");
        return std::to_string(crc32(0, reinterpret_cast<const Bytef*>(text.data()), static_cast<uInt>(text.size())));
    }
    inline std::string fingerprint(const fs::path& mods, const std::string& name)
    {
        Hash h{BCRYPT_SHA256_ALGORITHM};
        const std::string_view zero{"\0", 1};
        walk(mods / P(name), [&](const fs::path& full, const std::string& rel) {
            if (rel == "enabled.txt") return;
            h.add(rel).add(zero);
            std::string own = "?";
            try { own = hash_file(full, BCRYPT_SHA256_ALGORITHM); } catch (const std::exception&) {}
            h.add(own).add(zero);
        });
        return h.hex();
    }
    // name=hash:size[:d][c<number>];... d: carries a DLL, c: game files of its own.
    inline std::string manifest(const fs::path& mods)
    {
        if (!is_dir(mods)) return "";
        Lines out;
        for (const auto& n : mod_dirs(mods))
        {
            uint64_t size = 0;
            bool dll = false;
            walk(mods / P(n), [&](const fs::path& full, const std::string& rel) {
                if (const auto s = stat(full)) size += s->size;
                dll = dll || lower(rel).ends_with(".dll");
            });
            const auto own = content_id(mods, n);
            const auto flags = std::string{dll ? "d" : ""} + (own.empty() ? "" : "c" + own);
            out.push_back(n + "=" + fingerprint(mods, n).substr(0, 16) + ":" + std::to_string(size) + (flags.empty() ? "" : ":" + flags));
        }
        return join(out, ";");
    }
    inline std::pair<std::string, uint64_t> pack(const fs::path& mods, const Lines& names)
    {
        const auto here = mod_dirs(mods);
        ZipWriter z;
        uint64_t total = 0;
        bool any = false;
        for (const auto& n : names)
        {
            if (std::find(here.begin(), here.end(), n) == here.end()) continue;
            any = true;
            walk(mods / P(n), [&](const fs::path& full, const std::string& rel) {
                const auto s = stat(full);
                if (!s) fail_win(full);
                if ((total += s->size) > MAX_PACKED) throw std::invalid_argument("mod pack over " + std::to_string(MAX_PACKED) + " bytes");
                z.add(n + "/" + rel, read_file(full));
            });
        }
        if (!any) throw std::invalid_argument("no mods to send");
        return {z.finish(), total};
    }
    // Where one zip member goes: below root and nowhere else.
    inline fs::path safe_target(const fs::path& root, const std::string& arc)
    {
        fs::path out = root;
        bool any = false;
        for (const auto& p : split(replaced(arc, "\\", "/"), '/'))
        {
            if (p.empty() || p == ".") continue;
            // A colon is a drive or a hidden stream; Windows drops dots and spaces at the end of a name.
            if (p.find(':') != std::string::npos || p.back() == '.' || p.back() == ' ') throw std::invalid_argument("bad path in pack: " + arc);
            out /= P(p);
            any = true;
        }
        if (!any) throw std::invalid_argument("bad path in pack: " + arc);
        return out;
    }
    inline void write_manager(const fs::path& mods, const Lines& lines)
    {
        try { write_whole(mods / L"mods.txt", join(lines, "\n") + "\n"); } catch (const std::exception&) {}
    }
    inline void enable(const fs::path& mods, const Lines& names)
    {
        Lines added;
        for (const auto& n : names)
        {
            const auto marker = mods / P(n) / L"enabled.txt";
            if (!is_dir(mods / P(n)) || present(marker)) continue;
            try { write_plain(marker, ""); added.push_back(n); } catch (const std::exception&) {}
        }
        if (added.empty() || !present(mods / L"mods.txt")) return;
        auto lines = text_lines(read_or(mods / L"mods.txt"));
        const auto listed = enabled_in_manager(mods);
        for (const auto& n : added) if (!listed.contains(n)) lines.push_back(n + " : 1");
        write_manager(mods, lines);
    }
    // Checks and unpacks a received pack beside the mods, then moves it in. Returns the names.
    inline Lines install(const fs::path& mods, const fs::path& zip, const std::string& expect)
    {
        const Moving busy;
        const auto staging = mods / L".coop-incoming";
        Lines names;
        try
        {
            const auto digest = hash_file(zip, BCRYPT_SHA256_ALGORITHM).substr(0, 16);
            if (!expect.empty() && digest != expect.substr(0, 16)) throw std::invalid_argument("pack " + digest + " does not match the host's " + expect);
            remove_tree(staging);
            make_dirs(staging);
            const ZipReader z{read_file(zip)};
            uint64_t all = 0;
            for (const auto& e : z.entries) all += e.size;
            if (all > MAX_UNPACKED) throw std::invalid_argument("pack unpacks too large");
            for (const auto& e : z.entries)
            {
                const auto to = safe_target(staging, e.name);
                if (e.dir) { make_dirs(to); continue; }
                make_dirs(to.parent_path());
                write_plain(to, z.read(e));
            }
            for (const auto& n : list_dir(staging)) if (is_dir(staging / P(n))) names.push_back(n);
            if (names.empty()) throw std::invalid_argument("empty pack");
            for (const auto& n : names) for (const auto& s : SKIP) if (lower(n) == lower(s)) throw std::invalid_argument("pack contains a protected folder");
        }
        catch (...) { remove_tree(staging); discard(zip); throw; }
        const auto backup = mods / L".coop-backup" / P(stamp("%Y%m%d-%H%M%S"));
        const auto move = [](const fs::path& a, const fs::path& b) { if (!MoveFileExW(a.c_str(), b.c_str(), 0)) fail_win(a); };
        std::vector<std::pair<std::string, bool>> done; // (name, an old one is in backup)
        try
        {
            for (const auto& n : names)
            {
                const bool old = present(mods / P(n));
                if (old) { make_dirs(backup); move(mods / P(n), backup / P(n)); }
                done.emplace_back(n, old);
                move(staging / P(n), mods / P(n));
            }
        }
        catch (...)
        {
            // Put the mods that were here back: a half-changed set would neither load nor match the host.
            for (const auto& [n, old] : done)
            {
                remove_tree(mods / P(n));
                if (old) MoveFileExW((backup / P(n)).c_str(), (mods / P(n)).c_str(), 0);
            }
            remove_tree(staging);
            discard(zip);
            throw;
        }
        remove_tree(staging);
        discard(zip);
        enable(mods, names);
        return names;
    }

    inline bool word_char(char c) { return isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '-' || c == '+' || static_cast<unsigned char>(c) >= 0x80; }
    // "[v]1.2.3" at the start of s, "" when it is something else.
    inline std::string version_at(std::string_view s)
    {
        if (s.starts_with("v")) s.remove_prefix(1);
        if (s.empty() || !isdigit(static_cast<unsigned char>(s[0]))) return "";
        size_t n = 0;
        while (n < s.size() && word_char(s[n])) ++n;
        return std::string{s.substr(0, n)};
    }
    inline std::string_view skip_space(std::string_view s) { const auto a = s.find_first_not_of(" \t\f\v"); return a == std::string_view::npos ? std::string_view{} : s.substr(a); }
    inline std::string version_of(const fs::path& mods, const std::string& name)
    {
        const auto base = mods / P(name);
        const auto from_line = [](std::string_view s) { // Version: x, any case
            s = skip_space(s);
            if (lower(s.substr(0, 7)) != "version") return std::string{};
            s = skip_space(s.substr(7));
            if (!s.empty() && (s[0] == ':' || s[0] == '=')) s = skip_space(s.substr(1));
            if (s.starts_with("V")) s.remove_prefix(1);
            return version_at(s);
        };
        for (const auto* fn : {L"version.txt", L"CHANGELOG.md", L"README.txt", L"README.md"})
            for (const auto& line : text_lines(read_or(base / fn, 8192)))
            {
                std::string v;
                if (fn[0] == L'v') v = version_at(skip_space(line));
                else if (fn[0] == L'C') v = line.starts_with("##") ? version_at(skip_space(std::string_view{line}.substr(2))) : "";
                else v = from_line(line);
                if (!v.empty()) return v;
            }
        // "Some mod v1.2" in the first line of the README.
        const auto head = split(read_or(base / L"README.txt", 16384), '\n')[0];
        for (size_t i = 0; i + 1 < head.size(); ++i)
        {
            if ((head[i] != 'v' && head[i] != 'V') || (i && (isalnum(static_cast<unsigned char>(head[i - 1])) || head[i - 1] == '_' || static_cast<unsigned char>(head[i - 1]) >= 0x80))) continue;
            const auto v = version_at(std::string_view{head}.substr(i + 1));
            const auto dot = v.find('.');
            if (dot != std::string::npos && digits(v.substr(0, dot)) && dot + 1 < v.size() && isdigit(static_cast<unsigned char>(v[dot + 1])) && head[i + 1] != 'v') return v;
        }
        return "";
    }
    // The first mod-site address in its texts; other addresses never show up in the menu.
    inline std::string url_of(const fs::path& mods, const std::string& name)
    {
        for (const auto* fn : {L"README.txt", L"README.md", L"CHANGELOG.md", L"version.txt", L"Scripts\\main.lua"})
        {
            const auto text = read_or(mods / P(name) / fn, 16384);
            for (size_t at = 0; (at = text.find("http", at)) != std::string::npos; ++at)
            {
                std::string_view s = std::string_view{text}.substr(at);
                size_t n = s.starts_with("https://") ? 8 : s.starts_with("http://") ? 7 : 0;
                if (!n) continue;
                if (s.substr(n).starts_with("www.")) n += 4;
                for (const std::string_view site : {"github.com/", "nexusmods.com/", "thunderstore.io/", "modworkshop.net/", "gitlab.com/", "codeberg.org/", "curseforge.com/", "mod.io/"})
                {
                    if (!s.substr(n).starts_with(site)) continue;
                    size_t end = n + site.size();
                    const size_t from = end;
                    while (end < s.size() && (isalnum(static_cast<unsigned char>(s[end])) || (s[end] && std::strchr("._~/%-", s[end])))) ++end;
                    if (end == from) break;
                    while (s[end - 1] == '.') --end;
                    return std::string{s.substr(0, end)};
                }
            }
        }
        return "";
    }

    // Pak mods (Content/Paks/~mods, off: Content/~mods.av) and AssetBridge (Win64/version.dll, off: .av).
    using Units = std::map<std::string, Lines>;
    struct Extra
    {
        fs::path win64, on, off;
        explicit Extra(const fs::path& mods) : win64(fs::absolute(mods).parent_path().parent_path())
        {
            const auto content = win64.parent_path().parent_path() / L"Content";
            on = content / L"Paks" / L"~mods";
            off = content / L"~mods.av";
        }
        static Units units(const fs::path& dir)
        {
            Units out;
            for (const auto& f : list_or(dir))
            {
                if (is_dir(dir / P(f))) { if (f != "AssetBridge" && f[0] != '.') out[f].push_back(f); continue; }
                const auto dot = f.rfind('.');
                if (dot == std::string::npos || dot == 0) continue;
                const auto ext = lower(f.substr(dot));
                if (ext == ".pak" || ext == ".utoc" || ext == ".ucas" || ext == ".sig") out[f.substr(0, dot)].push_back(f);
            }
            return out;
        }
        static bool is_bridge(const fs::path& dll) { return read_or(dll).find("AssetBridge") != std::string::npos; }
        std::optional<bool> bridge() const // nothing when it is not installed
        {
            const auto dll = win64 / L"version.dll";
            if (present(dll)) return is_bridge(dll) ? std::optional{true} : std::nullopt;
            return is_bridge(win64 / L"version.dll.av") ? std::optional{false} : std::nullopt;
        }
        static void move(const fs::path& from, const fs::path& to, const Lines& entries)
        {
            make_dirs(to);
            for (const auto& f : entries)
            {
                if (is_dir(to / P(f))) remove_tree(to / P(f));
                else if (present(to / P(f))) remove_file(to / P(f));
                replace(from / P(f), to / P(f));
            }
        }
        std::vector<Entry> catalog() const
        {
            std::vector<Entry> out;
            const auto a = units(on), b = units(off);
            for (const auto* u : {&a, &b}) for (const auto& [n, f] : *u) if (u == &a || !a.contains(n)) out.push_back({"pak:" + n, u == &a, ""});
            std::stable_sort(out.begin(), out.end(), [](const auto& x, const auto& y) { return x.name < y.name; });
            std::stable_sort(out.begin(), out.end(), [](const auto& x, const auto& y) { return lower(x.name) < lower(y.name); });
            if (const auto is = bridge()) out.insert(out.begin(), {"dll:AssetBridge", *is, ""});
            return out;
        }
        Lines set(const std::set<std::string>& wanted) const
        {
            Lines changed;
            const auto is = bridge();
            if (is && wanted.contains("dll:AssetBridge") != *is) try
            {
                const auto dll = win64 / L"version.dll", av = win64 / L"version.dll.av";
                replace(*is ? dll : av, *is ? av : dll);
                if (is_dir((*is ? on : off) / L"AssetBridge")) move(*is ? on : off, *is ? off : on, {"AssetBridge"});
                changed.push_back("dll:AssetBridge");
            }
            catch (const std::exception&) {}
            const auto a = units(on), b = units(off);
            std::set<std::string> all;
            for (const auto* u : {&a, &b}) for (const auto& [n, f] : *u) all.insert(n);
            for (const auto& n : all) try
            {
                const bool want = wanted.contains("pak:" + n);
                if (want && b.contains(n) && !a.contains(n)) move(off, on, b.at(n));
                else if (!want && a.contains(n)) move(on, off, a.at(n));
                else continue;
                changed.push_back("pak:" + n);
            }
            catch (const std::exception&) {}
            return changed;
        }
    };

    inline std::vector<Entry> own_catalog(const fs::path& mods)
    {
        std::vector<Entry> out;
        const auto on = mod_dirs(mods);
        for (const auto& n : list_or(mods))
            if (!SKIP.contains(n) && !HIDDEN.contains(n) && n[0] != '.' && is_dir(mods / P(n)))
                out.push_back({n, std::find(on.begin(), on.end(), n) != on.end(), version_of(mods, n)});
        std::stable_sort(out.begin(), out.end(), [](const auto& x, const auto& y) { return lower(x.name) < lower(y.name); });
        return out;
    }
    inline std::string encode_catalog(const fs::path& mods)
    {
        if (!is_dir(mods)) return "";
        Lines out;
        auto all = own_catalog(mods);
        for (const auto& e : Extra{mods}.catalog()) all.push_back(e);
        for (const auto& e : all)
        {
            std::string v;
            for (const char c : e.version) if (isalnum(static_cast<unsigned char>(c)) || (c && std::strchr("._+ -", c))) v += c;
            const auto url = url_of(mods, e.name);
            out.push_back(e.name + "=" + (e.on ? "1:" : "0:") + v + (url.empty() ? "" : "@" + url));
        }
        return join(out, ";");
    }
    // Switches the listed mods on and every other listed one off, from the game's next start.
    inline Lines set_enabled(const fs::path& mods, const Lines& names)
    {
        const Moving busy;
        const std::set<std::string> wanted{names.begin(), names.end()};
        auto changed = Extra{mods}.set(wanted);
        std::set<std::string> known;
        for (const auto& e : own_catalog(mods))
        {
            known.insert(e.name);
            const bool want = wanted.contains(e.name);
            const auto marker = mods / P(e.name) / L"enabled.txt", off = mods / P(e.name) / L"enabled.txt.av";
            try
            {
                if (want && !present(marker)) { if (present(off)) replace(off, marker); else write_plain(marker, ""); }
                else if (!want && present(marker)) replace(marker, off);
            }
            catch (const std::exception&) { continue; }
            if (want != e.on) changed.push_back(e.name);
        }
        if (!present(mods / L"mods.txt")) return changed;
        auto lines = text_lines(read_or(mods / L"mods.txt"));
        std::set<std::string> seen;
        for (auto& line : lines)
        {
            const auto at = line.find(':');
            const auto n = at == std::string::npos ? "" : strip(line.substr(0, at));
            if (!known.contains(n) || skip_space(line).starts_with(";")) continue;
            seen.insert(n);
            line = n + (wanted.contains(n) ? " : 1" : " : 0");
        }
        for (const auto& n : wanted) if (known.contains(n) && !seen.contains(n)) lines.push_back(n + " : 1");
        write_manager(mods, lines);
        return changed;
    }
} // namespace coopsync::net::modpack
