// A wrong memory access in the network part skips the line it came from instead of taking the
// game with it: it becomes an exception, caught where a bad line is. Only on the network
// part's own threads, and only in our code or the C++ runtime's: unwinding through Steam's or
// Windows' code would leave their locks taken and hang the game. Needs /EHa (net.cpp).
// Ruined memory and abort() cannot be caught (tried 2027-01-01).
#pragma once

#include <eh.h>
#include <malloc.h>

#include "net_util.hpp"

namespace coopsync::net
{
    struct Fault : std::runtime_error { using std::runtime_error::runtime_error; };
    inline const std::string FAULT_WORD = "minnesfel"; // what the bug report counts in coopnet.log
    inline std::atomic<int> g_faults{0};
    // Counted where it is caught: on_fault runs more than once for one fault.
    inline void count_fault(const std::exception& e) { if (dynamic_cast<const Fault*>(&e)) ++g_faults; }

    // A stack that ran out is caught on our own threads only (own_stack), which keep room for it.
    // Whoever caught it calls mend_stack after the catch: without it the next one ends the game.
    inline thread_local bool t_own_stack = false, t_ran_out = false;
    inline void own_stack() { ULONG room = 128 << 10; t_own_stack = SetThreadStackGuarantee(&room) != 0; }
    inline void mend_stack() { if (std::exchange(t_ran_out, false)) _resetstkoflw(); }

    inline HMODULE module_at(const void* at)
    {
        HMODULE m{};
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR>(at), &m);
        return m;
    }
    inline void on_fault(unsigned code, EXCEPTION_POINTERS* p)
    {
        const auto* r = p->ExceptionRecord;
        const bool ran_out = code == EXCEPTION_STACK_OVERFLOW && t_own_stack;
        if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_INT_DIVIDE_BY_ZERO && !ran_out) return;
        const HMODULE m = module_at(r->ExceptionAddress), self = module_at(reinterpret_cast<const void*>(&on_fault));
        const bool ours = m && (m == self || m == GetModuleHandleW(L"vcruntime140.dll") || m == GetModuleHandleW(L"ucrtbase.dll") || m == GetModuleHandleW(L"msvcp140.dll"));
        char file[MAX_PATH]{}, text[MAX_PATH + 120];
        if (m) GetModuleFileNameA(m, file, MAX_PATH - 1);
        const char* name = strrchr(file, '\\');
        snprintf(text, sizeof(text), "%s %08X i %s+0x%llx", FAULT_WORD.c_str(), code, name ? name + 1 : m ? file : "okänd kod",
                 static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(r->ExceptionAddress) - reinterpret_cast<uintptr_t>(m)));
        if (ours) { t_ran_out = ran_out; throw Fault(text); }
        // Goes on as before, to the game's crash handler. Asked again at every try on the way: said once.
        static std::atomic<bool> said{false};
        if (said.exchange(true)) return;
        const auto line = "coopnet: " + std::string{text} + ", går inte att hoppa över\n";
        DWORD n;
        if (g_log != INVALID_HANDLE_VALUE) WriteFile(g_log, line.data(), static_cast<DWORD>(line.size()), &n, nullptr);
    }
    // For as long as it lives, on the thread that made it.
    struct Guarded
    {
        const _se_translator_function was = _set_se_translator(on_fault);
        ~Guarded() { _set_se_translator(was); }
        Guarded() = default;
        Guarded(const Guarded&) = delete;
        Guarded& operator=(const Guarded&) = delete;
    };
    template <class F> void start_thread(F f) { std::thread([f = std::move(f)]() mutable { const Guarded g; own_stack(); f(); }).detach(); }

#ifdef NET_FAULT_TEST
    __declspec(noinline) inline int deeper(int n) { volatile char room[2000]; room[n % 2000] = 1; return n > 1 << 30 ? 0 : deeper(n + 1) + room[n % 2000]; }
    // fault|<seq>|<kind> from the mod, in builds for tests only.
    __declspec(noinline) inline void make_fault(const std::string& kind)
    {
        static volatile int zero = 0;
        if (kind == "read") { volatile int got = *reinterpret_cast<volatile int*>(8); (void)got; }
        else if (kind == "write") *reinterpret_cast<volatile int*>(8) = 1;
        else if (kind == "divide") { volatile int one = 1; one = one / zero; }
        else if (kind == "copy") { std::string s(4000, 'x'); memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(zero + 16)), s.data(), s.size()); }
        else if (kind == "stack") deeper(0);
        else if (kind == "windows") GetSystemTimePreciseAsFileTime(reinterpret_cast<FILETIME*>(static_cast<uintptr_t>(zero + 8)));
    }
#endif
} // namespace coopsync::net
