// CoopSync's C++ part: the link to coopnet in shared memory (ring.hpp), for
// the Lua mod of the same folder. net.lua uses it when it is there and falls
// back to the files when it is not.
//   CoopNativeOpen(tag)  -> the memory's name (for coopnet), or nil
//   CoopNativeSend(text) -> true, or false when the ring has no room for it
//   CoopNativeRecv()     -> text, or nil when nothing came
//   CoopNativePeer()     -> 1: coopnet reads the ring, + 2: it writes to it
//   CoopNativeWrites()   -> says that the mod writes its lines to the ring now
//   CoopNativeTime()     -> microseconds, for measuring
//   CoopNativeFnv(text)  -> its 32-bit FNV-1a hash, as net.lua folds it
//   CoopNativeStartCoopnet(arguments) -> true when the mod's coopnet.exe was started
//   CoopNativeSaveDump("<save address>|<character id>[|<mode>]") -> text: read only,
//                          what a UVoyageSaveGame holds for the character
//                          (savedump.hpp, docs/guest-inventory-in-save.md)
//   CoopNativeHold / Alive / Object / Drop / First / Set -> objects.hpp: handles
//                          that cannot go stale, and the per-frame setters
//   CoopNativeHooks & co. -> hooks.hpp: the game's own calls (an actor's end,
//                          functions as they are called)
//   CoopNativeSpawn      -> spawn.hpp: an actor made in one step
//   CoopNativeSaveBytes / ApplyProps / Restore -> persist.hpp: a placed
//                          thing as the game's save record, and given to its copy
//   CoopNativeFieldsWatch / Changed -> fields.hpp: objects of a class that are
//       new or changed in the fields named
//   CoopNativeSettings... -> settings.hpp: what a player set at a module,
//                          its saved properties compared in memory
//   CoopNativeText... -> proptext.hpp: a value of the game as text and back,
//                          and a function called with its parameters as text
//   CoopNativeGate / Ward -> gate.hpp: one native function held for single
//                          objects, a float that falls with an actor
//   CoopNativeTubeRead / TubeDraw -> tube.hpp: the laying preview of a
//                          mounted cable, read in one game, drawn in another
//   CoopNativeNet...     -> net_thread.hpp: coopnet's work in the game itself, on a
//                          thread that never touches Lua or the game's objects
// The dump only reads; objects.hpp calls the game only
// inside a Lua call, on Lua's thread. Nothing here may throw:
// UE4SS turns an exception into a Lua error.
#include <cstdlib>
#include <cstring>
#include <unordered_set>
#include <mutex>
#include <string>

#include <Windows.h>

#include "created.hpp"
#include "hooks.hpp"
#include "fields.hpp"
#include "gate.hpp"
#include "live.hpp"
#include "net_thread.hpp"
#include "objects.hpp"
#include "persist.hpp"
#include "proptext.hpp"
#include "tube.hpp"
#include "ring.hpp"
#include "savedump.hpp"
#include "settings.hpp"
#include "spawn.hpp"
#include "ue4ss_abi.hpp"

using RC::Lua;

namespace
{
    constexpr auto LUA_MOD = L"CoopSync";
    constexpr size_t TAG_MAX = 32;

    HANDLE g_map{};
    HANDLE g_wake{};
    coopsync::Shared* g_shared{};
    std::string g_name;
    // A ring has one writer and one reader. Lua runs on one thread at a time in
    // UE4SS, but not always on the same one.
    std::mutex g_mutex;
    std::string g_in;

    void close()
    {
        if (g_shared) UnmapViewOfFile(g_shared);
        if (g_map) CloseHandle(g_map);
        if (g_wake) CloseHandle(g_wake);
        g_shared = nullptr;
        g_map = g_wake = nullptr;
        g_name.clear();
    }

    // The process id makes the name this game's own: two games on one
    // machine (the test bench, a split screen) each have their memory.
    bool open(const std::string& name)
    {
        const std::wstring wide = L"Local\\" + std::wstring(name.begin(), name.end());
        g_map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(coopsync::Shared), wide.c_str());
        if (g_map) g_shared = static_cast<coopsync::Shared*>(MapViewOfFile(g_map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(coopsync::Shared)));
        g_wake = CreateEventW(nullptr, FALSE, FALSE, (wide + L".wake").c_str());
        if (!g_shared || !g_wake)
        {
            close();
            return false;
        }
        g_name = name;
        return true;
    }

    bool valid_tag(std::string_view tag)
    {
        if (tag.empty() || tag.size() > TAG_MAX) return false;
        for (const char c : tag)
        {
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
            if (!ok) return false;
        }
        return true;
    }

    int open_ring(const Lua& lua)
    {
        std::string name;
        if (lua.is_string())
        {
            const auto tag = lua.get_string();
            if (valid_tag(tag)) name = "CoopSync." + std::to_string(GetCurrentProcessId()) + "." + std::string(tag);
        }
        std::lock_guard lock{g_mutex};
        if (!name.empty() && name != g_name)
        {
            close();
            open(name);
        }
        if (name.empty() || !g_shared)
        {
            lua.set_nil();
            return 1;
        }
        // A new start of the Lua mod (or the first): what coopnet wrote for the
        // one before is not for this one, as net.lua skips what is in in.log.
        g_shared->toGame.skip();
        g_shared->starts.fetch_add(1);
        g_shared->magic.store(coopsync::MAGIC, std::memory_order_release);
        lua.set_string(g_name.data(), g_name.size());
        return 1;
    }

    int send(const Lua& lua)
    {
        bool sent = false;
        if (lua.is_string())
        {
            // The text lives in Lua: used at once, before Lua runs again.
            const auto text = lua.get_string();
            std::lock_guard lock{g_mutex};
            sent = g_shared && g_shared->toPeer.write(text);
            if (sent) SetEvent(g_wake);
        }
        lua.set_bool(sent);
        return 1;
    }

    int recv(const Lua& lua)
    {
        std::lock_guard lock{g_mutex};
        g_in.clear();
        if (g_shared) g_shared->toGame.read(g_in);
        if (g_in.empty()) lua.set_nil();
        else lua.set_string(g_in.data(), g_in.size());
        return 1;
    }

    int peer(const Lua& lua)
    {
        std::lock_guard lock{g_mutex};
        double bits = 0;
        if (g_shared)
        {
            if (g_shared->peerReads.load(std::memory_order_acquire)) bits += 1;
            if (g_shared->peerWrites.load(std::memory_order_acquire)) bits += 2;
        }
        lua.set_number(bits);
        return 1;
    }

    int writes(const Lua& lua)
    {
        std::lock_guard lock{g_mutex};
        if (g_shared) g_shared->gameWrites.store(1, std::memory_order_release);
        lua.set_bool(g_shared != nullptr);
        return 1;
    }

    // net.lua hashes each state's line; a signal chip's program is 37 kB of
    // it, 2 ms in Lua.
    int fnv(const Lua& lua)
    {
        uint32_t h = 0x811c9dc5u;
        if (lua.is_string())
            for (const char c : lua.get_string()) h = (h ^ static_cast<unsigned char>(c)) * 0x01000193u;
        lua.set_integer(static_cast<int64_t>(h));
        return 1;
    }

    int time(const Lua& lua)
    {
        LARGE_INTEGER now, perSecond;
        QueryPerformanceCounter(&now);
        QueryPerformanceFrequency(&perSecond);
        lua.set_number(static_cast<double>(now.QuadPart) * 1e6 / static_cast<double>(perSecond.QuadPart));
        return 1;
    }

    // Only the coopnet.exe of this mod folder. Lua's os.execute goes through cmd.exe, whose
    // console window flashes by.
    int start_coopnet(const Lua& lua)
    {
        std::wstring args;
        if (lua.is_string())
        {
            const auto text = lua.get_string();
            const int n = MultiByteToWideChar(CP_ACP, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
            args.resize(static_cast<size_t>(n));
            MultiByteToWideChar(CP_ACP, 0, text.data(), static_cast<int>(text.size()), args.data(), n);
        }
        HMODULE self{};
        wchar_t path[1024]{};
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&start_coopnet), &self);
        const DWORD length = self ? GetModuleFileNameW(self, path, 1024) : 0;
        std::wstring exe{path, length < 1024 ? length : 0};
        bool started = false;
        for (int i = 0; i < 2; ++i) exe.resize(exe.find_last_of(L'\\') == std::wstring::npos ? 0 : exe.find_last_of(L'\\'));
        if (!exe.empty())
        {
            exe += L"\\coopnet\\coopnet.exe";
            std::wstring command = L"\"" + exe + L"\" " + args;
            STARTUPINFOW info{};
            info.cb = sizeof(info);
            PROCESS_INFORMATION process{};
            started = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &info, &process) != 0;
            if (started)
            {
                CloseHandle(process.hThread);
                CloseHandle(process.hProcess);
            }
        }
        lua.set_bool(started);
        return 1;
    }

    int net_chosen(const Lua& lua)
    {
        lua.set_bool(coopsync::net::chosen());
        return 1;
    }

    int net_start(const Lua& lua)
    {
        lua.set_bool(lua.is_string() && coopsync::net::start(std::string(lua.get_string())));
        return 1;
    }

    int net_send(const Lua& lua)
    {
        const bool sent = coopsync::net::g_engine && lua.is_string();
        if (sent) coopsync::net::g_engine->send(lua.get_string());
        lua.set_bool(sent);
        return 1;
    }

    int net_recv(const Lua& lua)
    {
        const auto text = coopsync::net::g_engine ? coopsync::net::g_engine->receive() : std::string{};
        if (text.empty()) lua.set_nil();
        else lua.set_string(text.data(), text.size());
        return 1;
    }

    int net_alive(const Lua& lua)
    {
        const auto quiet = coopsync::net::g_engine ? coopsync::net::g_engine->quiet() : std::nullopt;
        if (quiet) lua.set_number(*quiet);
        else lua.set_nil();
        return 1;
    }

    // mode: "" the character and the largest records; "classes" how many
    // records each class has; "c:<index>,<index>" the records of those classes;
    // "x:<id>,<id>" the raw blobs of those records, as hex.
    void dump_into(const uint8_t* save, uint64_t player, const char* mode, std::string* out)
    {
        if (std::strcmp(mode, "classes") == 0) savedump::classes(save, *out);
        else if (std::strncmp(mode, "c:", 2) == 0)
        {
            std::unordered_set<uint32_t> wanted;
            for (const char* p = mode + 2; *p;)
            {
                char* end = nullptr;
                const auto v = std::strtoul(p, &end, 10);
                if (end == p) break;
                wanted.insert(static_cast<uint32_t>(v));
                p = *end == ',' ? end + 1 : end;
            }
            savedump::records(save, wanted, *out);
        }
        else if (std::strncmp(mode, "x:", 2) == 0)
        {
            std::unordered_set<uint64_t> ids;
            for (const char* p = mode + 2; *p;)
            {
                char* end = nullptr;
                const auto v = std::strtoll(p, &end, 10);
                if (end == p) break;
                ids.insert(static_cast<uint64_t>(v));
                p = *end == ',' ? end + 1 : end;
            }
            savedump::blobs(save, ids, *out);
        }
        else savedump::dump(save, player, *out);
    }

    // Under SEH: an address that is not readable ends the dump, not the game.
    // No C++ object lives in this frame (required by __try).
    bool dump_guarded(const uint8_t* save, uint64_t player, const char* mode, std::string* out)
    {
        __try
        {
            dump_into(save, player, mode, out);
            return true;
        }
        __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH)
        {
            return false;
        }
    }

    int save_dump(const Lua& lua)
    {
        std::string arg;
        if (lua.is_string()) arg = std::string(lua.get_string());
        const auto bar = arg.find('|');
        const uint64_t address = bar == std::string::npos ? 0 : std::strtoull(arg.c_str(), nullptr, 10);
        const uint64_t player = bar == std::string::npos ? 0 : static_cast<uint64_t>(std::strtoll(arg.c_str() + bar + 1, nullptr, 10));
        const auto bar2 = bar == std::string::npos ? std::string::npos : arg.find('|', bar + 1);
        const std::string mode = bar2 == std::string::npos ? "" : arg.substr(bar2 + 1);
        std::string out;
        if (address < 0x10000) out = "no save address";
        else if (!dump_guarded(reinterpret_cast<const uint8_t*>(address), player, mode.c_str(), &out)) out += "read fault\n";
        lua.set_string(out.data(), out.size());
        return 1;
    }

    // "Reinstall" in UE4SS' mod list (and RestartMod) lets go of the DLL while
    // the Lua mod still holds its functions: the next call went into freed
    // memory (crash 2026-12-22). Held here, the code stays until the game ends.
    bool stay_loaded()
    {
        HMODULE self{};
        return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                                  reinterpret_cast<LPCWSTR>(&stay_loaded), &self) != 0;
    }

    class CoopSyncNative final : public RC::CppUserModBase
    {
      public:
        CoopSyncNative()
        {
            ModName = L"CoopSyncNative";
            ModVersion = L"1";
            g_in.reserve(coopsync::RING_BYTES);
            coopsync::net::loaded();
        }

        ~CoopSyncNative() override
        {
            // Lua goes on with what it asked for: hooks, listeners and the ring stay.
            if (m_stays) return;
            // The game would call a listener of an unloaded DLL.
            coopsync::hooks::stop();
            coopsync::gate::stop();
            coopsync::created::stop();
            coopsync::live::stop();
            std::lock_guard lock{g_mutex};
            close();
        }

        using CppUserModBase::on_lua_start;
        // Called before the Lua mod's main.lua runs. All its states share their
        // globals, so one registration serves hooks and timers as well.
        auto on_lua_start(RC::StringViewType mod, Lua& lua, Lua&, Lua&, Lua*) -> void override
        {
            if (mod != LUA_MOD) return;
            lua.register_function("CoopNativeOpen", &open_ring);
            lua.register_function("CoopNativeSend", &send);
            lua.register_function("CoopNativeRecv", &recv);
            lua.register_function("CoopNativePeer", &peer);
            lua.register_function("CoopNativeWrites", &writes);
            lua.register_function("CoopNativeTime", &time);
            lua.register_function("CoopNativeFnv", &fnv);
            lua.register_function("CoopNativeStartCoopnet", &start_coopnet);
            lua.register_function("CoopNativeSaveDump", &save_dump);
            lua.register_function("CoopNativeNetChosen", &net_chosen);
            lua.register_function("CoopNativeNetStart", &net_start);
            lua.register_function("CoopNativeNetSend", &net_send);
            lua.register_function("CoopNativeNetRecv", &net_recv);
            lua.register_function("CoopNativeNetAlive", &net_alive);
            // A new start of the Lua mod: its handles were for the one before.
            coopsync::objects::reset();
            coopsync::objects::register_all(lua);
            coopsync::created::register_all(lua);
            coopsync::live::register_all(lua);
            coopsync::fields::reset();
            coopsync::fields::register_all(lua);
            coopsync::hooks::reset();
            coopsync::hooks::register_all(lua);
            coopsync::spawn::reset();
            coopsync::spawn::register_all(lua);
            coopsync::persist::reset();
            coopsync::persist::register_all(lua);
            coopsync::settings::reset();
            coopsync::settings::register_all(lua);
            coopsync::proptext::reset();
            coopsync::proptext::register_all(lua);
            coopsync::tube::reset();
            coopsync::tube::register_all(lua);
            coopsync::gate::reset();
            coopsync::gate::register_all(lua);
        }

      private:
        const bool m_stays = stay_loaded();
    };
} // namespace

// The only word a closing game gives: UE4SS does not unload its mods.
BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_DETACH) coopsync::net::ending();
    return TRUE;
}

extern "C" __declspec(dllexport) RC::CppUserModBase* start_mod()
{
    return new CoopSyncNative();
}

extern "C" __declspec(dllexport) void uninstall_mod(RC::CppUserModBase* mod)
{
    delete mod;
}
