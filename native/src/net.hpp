// What main.cpp uses of the network part (net.cpp).
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace coopsync::net
{
    bool has_engine();
    void engine_send(std::string_view line);
    std::string engine_receive();
    std::optional<double> engine_quiet();
    bool is_chosen();
    bool start_engine(const std::string& arguments);
    void mod_loaded();
    void game_ending();
} // namespace coopsync::net
