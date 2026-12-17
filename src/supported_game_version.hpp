#pragma once

#include "version.hpp"
#include <algorithm>
#include <string>
#include <string_view>

namespace ets2la_plugin {
inline bool supports_game_version(const char* game_name)
{
    std::string supported(GAME_VERSION);
    supported.erase(std::remove(supported.begin(), supported.end(), 'x'), supported.end());
    return std::string_view(game_name).find(supported) != std::string_view::npos;
}
}
