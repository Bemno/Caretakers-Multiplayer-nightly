// The network part, compiled by itself: net_fault.hpp needs /EHa, the rest of main.dll does not.
#include "net_thread.hpp"

#include "net.hpp"

namespace coopsync::net
{
    bool has_engine() { return g_engine != nullptr; }
    void engine_send(std::string_view line) { if (g_engine) g_engine->send(line); }
    std::string engine_receive() { return g_engine ? g_engine->receive() : std::string{}; }
    std::optional<double> engine_quiet() { return g_engine ? g_engine->quiet() : std::nullopt; }
    bool is_chosen() { return chosen(); }
    bool start_engine(const std::string& arguments) { return start(arguments); }
    void mod_loaded() { loaded(); }
    void game_ending() { ending(); }
} // namespace coopsync::net
