#pragma once

#include "navigation_game_protocol.hpp"
#include <scssdk_telemetry.h>

namespace link_ets2_nav {
GameInfo read_game_info(const scs_telemetry_init_params_v101_t& sdk, scs_u32_t sdk_version);
}
