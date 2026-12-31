// What the network part (net_*.hpp) shares: text, paths, whole-file writes, hashes, time.
// It runs on a thread of its own and never touches Unreal, UE4SS or Lua.
#pragma once

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <WinSock2.h>
#include <WS2tcpip.h>
#include <Windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <bcrypt.h>

#include "../vendor/nlohmann/json.hpp"

namespace coopsync::net
{
    namespace fs = std::filesystem;
    using json = nlohmann::json;
    using Lines = std::vector<std::string>;

    inline std::wstring wide(std::string_view s)
    {
        std::wstring out(static_cast<size_t>(MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0)), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), static_cast<int>(out.size()));
        return out;
    }
    inline std::string utf8(std::wstring_view s)
    {
        std::string out(static_cast<size_t>(WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr)), '\0');
        WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
        return out;
    }
    inline fs::path P(std::string_view s) { return fs::path{wide(s)}; }
    inline std::string U(const fs::path& p) { return utf8(p.native()); }

    // Invalid UTF-8 from the network or a log becomes U+FFFD, one for each cut-off character as
    // Python's "replace" does it; Windows' own conversion counts them differently.
    inline std::string clean_utf8(std::string_view s)
    {
        std::string out;
        out.reserve(s.size());
        for (size_t i = 0; i < s.size();)
        {
            const auto c = static_cast<unsigned char>(s[i]);
            const size_t need = c < 0x80 ? 1u : c >= 0xC2 && c <= 0xDF ? 2u : c >= 0xE0 && c <= 0xEF ? 3u : c >= 0xF0 && c <= 0xF4 ? 4u : 0u;
            size_t have = 1;
            for (; have < need && i + have < s.size(); ++have)
            {
                const auto x = static_cast<unsigned char>(s[i + have]);
                const unsigned low = have > 1 ? 0x80u : c == 0xE0 ? 0xA0u : c == 0xF0 ? 0x90u : 0x80u, high = have > 1 ? 0xBFu : c == 0xED ? 0x9Fu : c == 0xF4 ? 0x8Fu : 0xBFu;
                if (x < low || x > high) break;
            }
            if (have == need) out += s.substr(i, need);
            else out += "\xEF\xBF\xBD";
            i += have;
        }
        return out;
    }

    inline Lines split(std::string_view s, char by, size_t most = SIZE_MAX)
    {
        Lines out;
        while (out.size() + 1 < most)
        {
            const auto at = s.find(by);
            if (at == std::string_view::npos) break;
            out.emplace_back(s.substr(0, at));
            s.remove_prefix(at + 1);
        }
        out.emplace_back(s);
        return out;
    }
    inline std::string join(const Lines& parts, std::string_view by)
    {
        std::string out;
        for (size_t i = 0; i < parts.size(); ++i) { if (i) out += by; out += parts[i]; }
        return out;
    }
    inline std::string strip(std::string_view s)
    {
        const auto a = s.find_first_not_of(" \t\r\n\f\v");
        return a == std::string_view::npos ? "" : std::string{s.substr(a, s.find_last_not_of(" \t\r\n\f\v") - a + 1)};
    }
    inline std::string replaced(std::string s, std::string_view a, std::string_view b)
    {
        for (size_t at = 0; (at = s.find(a, at)) != std::string::npos; at += b.size()) s.replace(at, a.size(), b);
        return s;
    }
    // A field for a '|' line.
    inline std::string field(std::string_view s) { return replaced(replaced(replaced(std::string{s}, "|", "/"), "\n", " "), "\r", " "); }
    inline std::string arg(const Lines& a, size_t i) { return i < a.size() ? a[i] : ""; }
    inline std::string lower(std::string_view s)
    {
        auto w = wide(s);
        if (!w.empty()) LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, w.data(), static_cast<int>(w.size()), w.data(), static_cast<int>(w.size()), nullptr, nullptr, 0);
        return utf8(w);
    }
    inline bool digits(std::string_view s) { return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; }); }
    inline bool hex(std::string_view s, size_t n)
    {
        return s.size() == n && std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
    }
    template <class T = int64_t> T number(std::string_view s)
    {
        T v{};
        const auto r = std::from_chars(s.data(), s.data() + s.size(), v);
        if (s.empty() || r.ec != std::errc{} || r.ptr != s.data() + s.size()) throw std::invalid_argument("not a number: " + std::string{s.substr(0, 40)});
        return v;
    }

    inline double monotonic()
    {
        LARGE_INTEGER now, per;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&per);
        return static_cast<double>(now.QuadPart) / static_cast<double>(per.QuadPart);
    }
    // 100 ns since 1601 as Python's st_mtime: whole seconds and nanoseconds, added as doubles,
    // so a manifest written by coopnet.py compares equal.
    inline double unix_time(uint64_t ticks)
    {
        const int64_t t = static_cast<int64_t>(ticks) - 116444736000000000ll;
        int64_t s = t / 10000000, r = t % 10000000;
        if (r < 0) { r += 10000000; --s; }
        return static_cast<double>(s) + 1e-9 * static_cast<double>(r * 100);
    }
    inline uint64_t ticks_of(double unix) { return static_cast<uint64_t>(unix * 1e7) + 116444736000000000ull; }
    inline uint64_t quad(FILETIME f) { return static_cast<uint64_t>(f.dwHighDateTime) << 32 | f.dwLowDateTime; }
    inline double now_unix() { FILETIME f; GetSystemTimePreciseAsFileTime(&f); return unix_time(quad(f)); }
    inline std::string stamp(const char* format)
    {
        const time_t t = time(nullptr);
        tm local{};
        localtime_s(&local, &t);
        char out[64];
        return {out, strftime(out, sizeof(out), format, &local)};
    }

    [[noreturn]] inline void fail_win(const fs::path& p, DWORD code = GetLastError())
    {
        throw fs::filesystem_error("file", p, std::error_code{static_cast<int>(code), std::system_category()});
    }
    // system_category's text is in the ANSI code page of the player's Windows.
    inline std::string describe(const std::exception& e)
    {
        if (const auto* f = dynamic_cast<const fs::filesystem_error*>(&e))
        {
            wchar_t text[512]{};
            FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, static_cast<DWORD>(f->code().value()), 0, text, 512, nullptr);
            return "[WinError " + std::to_string(f->code().value()) + "] " + strip(utf8(text)) + (f->path1().empty() ? "" : ": '" + U(f->path1()) + "'");
        }
        return clean_utf8(e.what());
    }
    inline int error_code(const std::exception& e)
    {
        const auto* f = dynamic_cast<const fs::filesystem_error*>(&e);
        return f ? f->code().value() : 0;
    }

    struct Stat { uint64_t size; double mtime, ctime; bool dir; };
    inline std::optional<Stat> stat(const fs::path& p)
    {
        WIN32_FILE_ATTRIBUTE_DATA d;
        if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &d)) return {};
        return Stat{static_cast<uint64_t>(d.nFileSizeHigh) << 32 | d.nFileSizeLow, unix_time(quad(d.ftLastWriteTime)),
                    unix_time(quad(d.ftCreationTime)), (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0};
    }
    inline bool present(const fs::path& p) { return stat(p).has_value(); }
    inline bool is_file(const fs::path& p) { const auto s = stat(p); return s && !s->dir; }
    inline bool is_dir(const fs::path& p) { const auto s = stat(p); return s && s->dir; }

    struct Handle
    {
        HANDLE h{INVALID_HANDLE_VALUE};
        explicit Handle(HANDLE x) : h(x) {}
        ~Handle() { if (h && h != INVALID_HANDLE_VALUE) CloseHandle(h); }
        Handle(const Handle&) = delete;
        Handle& operator=(const Handle&) = delete;
        explicit operator bool() const { return h && h != INVALID_HANDLE_VALUE; }
    };

    // Other programs may go on writing, moving and deleting it meanwhile: the game's logs are open.
    inline HANDLE open_read(const fs::path& p)
    {
        return CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    }
    // f(block) for each part of the file.
    template <class F> void each_block(const fs::path& p, F&& f)
    {
        const Handle in{open_read(p)};
        if (!in) fail_win(p);
        std::string block(1 << 18, '\0');
        for (DWORD n;;)
        {
            if (!ReadFile(in.h, block.data(), static_cast<DWORD>(block.size()), &n, nullptr)) fail_win(p);
            if (!n) return;
            f(std::string_view{block.data(), n});
        }
    }
    inline std::string read_file(const fs::path& p, uint64_t from = 0, uint64_t most = UINT64_MAX)
    {
        const Handle in{open_read(p)};
        if (!in) fail_win(p);
        LARGE_INTEGER at;
        at.QuadPart = static_cast<LONGLONG>(from);
        if (from && !SetFilePointerEx(in.h, at, nullptr, FILE_BEGIN)) fail_win(p);
        std::string out;
        while (out.size() < most)
        {
            const size_t was = out.size(), ask = static_cast<size_t>(std::min<uint64_t>(1 << 20, most - was));
            out.resize(was + ask);
            DWORD n = 0;
            const bool ok = ReadFile(in.h, out.data() + was, static_cast<DWORD>(ask), &n, nullptr);
            out.resize(was + (ok ? n : 0));
            if (!ok) fail_win(p);
            if (!n) break;
        }
        return out;
    }
    inline std::string read_or(const fs::path& p, uint64_t most = UINT64_MAX)
    {
        try { return read_file(p, 0, most); } catch (const std::exception&) { return {}; }
    }
    inline void write_all(HANDLE h, std::string_view data, const fs::path& p)
    {
        while (!data.empty())
        {
            DWORD n = 0;
            if (!WriteFile(h, data.data(), static_cast<DWORD>(std::min<size_t>(data.size(), 1 << 20)), &n, nullptr)) fail_win(p);
            data.remove_prefix(n);
        }
    }
    inline void write_plain(const fs::path& p, std::string_view data)
    {
        const Handle out{CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr)};
        if (!out) fail_win(p);
        write_all(out.h, data, p);
    }
    inline void replace(const fs::path& a, const fs::path& b)
    {
        if (!MoveFileExW(a.c_str(), b.c_str(), MOVEFILE_REPLACE_EXISTING)) fail_win(a);
    }
    inline void set_mtime(const fs::path& p, double unix)
    {
        const Handle h{CreateFileW(p.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr)};
        const uint64_t t = ticks_of(unix);
        const FILETIME f{static_cast<DWORD>(t), static_cast<DWORD>(t >> 32)};
        if (!h || !SetFileTime(h.h, nullptr, nullptr, &f)) fail_win(p);
    }
    // The process can end at any moment: a file is either the old one or all of the new one.
    inline void write_whole(const fs::path& p, std::string_view data, double mtime = 0)
    {
        fs::path part = p;
        part += "." + std::to_string(GetCurrentProcessId()) + ".part";
        write_plain(part, data);
        if (mtime > 0) set_mtime(part, mtime);
        replace(part, p);
    }
    // Keeps the change time, as shutil.copy2.
    inline void copy_to(const fs::path& a, const fs::path& b)
    {
        fs::path to = is_dir(b) ? b / a.filename() : b;
        if (!CopyFileW(a.c_str(), to.c_str(), FALSE)) fail_win(a);
    }
    inline void copy_whole(const fs::path& a, const fs::path& b)
    {
        fs::path part = b;
        part += ".part";
        copy_to(a, part);
        replace(part, b);
    }
    inline void remove_file(const fs::path& p) { if (!DeleteFileW(p.c_str())) fail_win(p); }
    inline void discard(const fs::path& p) { DeleteFileW(p.c_str()); }
    inline void remove_tree(const fs::path& p) { std::error_code e; fs::remove_all(p, e); }
    inline void make_dirs(const fs::path& p)
    {
        std::error_code e;
        fs::create_directories(p, e);
        if (!is_dir(p)) throw fs::filesystem_error("file", p, e);
    }
    // Names in a folder, sorted by code point as Python sorts them (UTF-8 bytes sort the same way).
    inline Lines list_dir(const fs::path& p)
    {
        WIN32_FIND_DATAW d;
        const HANDLE h = FindFirstFileW((p / L"*").c_str(), &d);
        if (h == INVALID_HANDLE_VALUE) fail_win(p);
        Lines out;
        do
        {
            const std::wstring_view n{d.cFileName};
            if (n != L"." && n != L"..") out.push_back(utf8(n));
        } while (FindNextFileW(h, &d));
        FindClose(h);
        std::sort(out.begin(), out.end());
        return out;
    }
    inline Lines list_or(const fs::path& p) { return is_dir(p) ? list_dir(p) : Lines{}; }
    // As os.walk with sorted folders and files: a folder's files first, then its sub folders. rel uses '/'.
    inline void walk(const fs::path& base, const std::function<void(const fs::path&, const std::string&)>& f, const std::string& rel = {})
    {
        Lines dirs;
        const fs::path here = rel.empty() ? base : base / P(rel);
        for (const auto& n : list_or(here))
        {
            const auto r = rel.empty() ? n : rel + "/" + n;
            if (is_dir(here / P(n))) dirs.push_back(r);
            else f(here / P(n), r);
        }
        for (const auto& r : dirs) walk(base, f, r);
    }
    inline void copy_tree(const fs::path& a, const fs::path& b)
    {
        make_dirs(b);
        walk(a, [&](const fs::path& from, const std::string& rel) { const auto to = b / P(rel); make_dirs(to.parent_path()); copy_to(from, to); });
    }

    class Hash
    {
        BCRYPT_ALG_HANDLE m_alg{};
        BCRYPT_HASH_HANDLE m_hash{};
        ULONG m_size{};

      public:
        explicit Hash(LPCWSTR kind)
        {
            ULONG n;
            if (BCryptOpenAlgorithmProvider(&m_alg, kind, nullptr, 0) || BCryptGetProperty(m_alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&m_size), sizeof(m_size), &n, 0)
                || BCryptCreateHash(m_alg, &m_hash, nullptr, 0, nullptr, 0, 0)) throw std::runtime_error("no hash provider");
        }
        ~Hash() { if (m_hash) BCryptDestroyHash(m_hash); if (m_alg) BCryptCloseAlgorithmProvider(m_alg, 0); }
        Hash(const Hash&) = delete;
        Hash& operator=(const Hash&) = delete;
        Hash& add(std::string_view s) { BCryptHashData(m_hash, reinterpret_cast<PUCHAR>(const_cast<char*>(s.data())), static_cast<ULONG>(s.size()), 0); return *this; }
        std::string hex()
        {
            UCHAR raw[64];
            BCryptFinishHash(m_hash, raw, m_size, 0);
            std::string out;
            for (ULONG i = 0; i < m_size; ++i) { char b[3]; snprintf(b, 3, "%02x", raw[i]); out += b; }
            return out;
        }
    };
    inline std::string sha1(std::string_view s) { return Hash{BCRYPT_SHA1_ALGORITHM}.add(s).hex(); }
    inline std::string sha256(std::string_view s) { return Hash{BCRYPT_SHA256_ALGORITHM}.add(s).hex(); }
    inline std::string hash_file(const fs::path& p, LPCWSTR kind)
    {
        Hash h{kind};
        each_block(p, [&](std::string_view b) { h.add(b); });
        return h.hex();
    }
    inline std::string random_hex(size_t n)
    {
        std::string raw(n / 2, '\0'), out;
        BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(raw.data()), static_cast<ULONG>(raw.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        for (const unsigned char c : raw) { char b[3]; snprintf(b, 3, "%02x", c); out += b; }
        return out;
    }

    inline std::string base64(std::string_view s)
    {
        static constexpr char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::string out;
        out.reserve((s.size() + 2) / 3 * 4);
        for (size_t i = 0; i < s.size(); i += 3)
        {
            const size_t left = s.size() - i;
            const auto at = [&](size_t k) { return k < left ? static_cast<uint32_t>(static_cast<unsigned char>(s[i + k])) : 0u; };
            const uint32_t v = at(0) << 16 | at(1) << 8 | at(2);
            out += A[v >> 18];
            out += A[v >> 12 & 63];
            out += left > 1 ? A[v >> 6 & 63] : '=';
            out += left > 2 ? A[v & 63] : '=';
        }
        return out;
    }
    inline std::string unbase64(std::string_view s)
    {
        std::string out;
        uint32_t v = 0;
        int bits = 0;
        for (const char c : s)
        {
            int d;
            if (c >= 'A' && c <= 'Z') d = c - 'A';
            else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
            else if (c >= '0' && c <= '9') d = c - '0' + 52;
            else if (c == '+') d = 62;
            else if (c == '/') d = 63;
            else if (c == '=') break;
            else throw std::invalid_argument("bad base64");
            v = v << 6 | static_cast<uint32_t>(d);
            if ((bits += 6) >= 8) out += static_cast<char>(v >> (bits -= 8) & 0xFF);
        }
        return out;
    }

    // --- log: io\<name>\coopnet.log, the name the bug reports know. Flushed per line.
    inline std::mutex g_log_lock;
    inline HANDLE g_log = INVALID_HANDLE_VALUE;
    inline void open_log(const fs::path& p)
    {
        fs::path prev = p.parent_path() / L"coopnet.prev.log";
        MoveFileExW(p.c_str(), prev.c_str(), MOVEFILE_REPLACE_EXISTING);
        const std::lock_guard lock{g_log_lock};
        g_log = CreateFileW(p.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS, 0, nullptr);
    }
    inline void log(const std::string& text)
    {
        const std::string line = "coopnet: " + text + "\n";
        // Not waited for: when the process ends, a thread that is gone may hold it.
        std::unique_lock lock{g_log_lock, std::defer_lock};
        for (int i = 0; i < 50 && !lock.try_lock(); ++i) Sleep(1);
        DWORD n;
        if (g_log != INVALID_HANDLE_VALUE) WriteFile(g_log, line.data(), static_cast<DWORD>(line.size()), &n, nullptr);
    }
} // namespace coopsync::net
