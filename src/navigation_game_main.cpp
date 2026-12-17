#include "navigation_game_session.hpp"
#include "navigation_game_info.hpp"
#include "navigation_game_sources.hpp"
#include "prism/controllers/base_ctrl.hpp"
#include "prism/controllers/game_ctrl.hpp"
#include "prism/navigation/gps_manager.hpp"
#include "prism/traffic/game_traffic.hpp"
#include "supported_game_version.hpp"

#include <memory>
#include <stdexcept>

namespace {
namespace prism = ets2la_plugin::prism;
std::unique_ptr<link_ets2_nav::NavigationGameSession> session;

link_ets2_nav::Route read_route()
{
    const auto gps = prism::gps_manager_t::get();
    return gps ? link_ets2_nav::collect_route(gps->simple_route_source.route_task) : std::nullopt;
}

link_ets2_nav::Lights read_lights()
{
    const auto base = prism::base_ctrl_u::get();
    const auto traffic = prism::game_traffic_u::get();
    return link_ets2_nav::collect_lights(base ? base->get_nearby_kdop_items() : nullptr,
        traffic ? &traffic->traffic_objects_1 : nullptr);
}

template<class Scan>
bool scan_source(scs_log_t log, const char* unavailable, Scan scan)
{
    try {
        if (scan())
            return true;
        log(SCS_LOG_TYPE_warning, unavailable);
    }
    catch (const std::runtime_error& error) {
        log(SCS_LOG_TYPE_warning, error.what());
    }
    return false;
}
}

std::unique_ptr<link_ets2_nav::NavigationGameSession> link_ets2_nav::start_navigation_game(
    const scs_telemetry_init_params_v101_t& sdk, std::function<Route()> read_sdk_route,
    std::function<Lights()> read_traffic_lights, const wchar_t* pipe_name, std::shared_ptr<const GameInfo> game)
{
    const auto base = scan_source(sdk.common.log, "Game object sources are unavailable",
        prism::base_ctrl_u::scan_instance);
    const auto route = base && scan_source(sdk.common.log, "SDK route source is unavailable",
        prism::game_ctrl_u::scan_patterns);
    const auto lights = base &&
        scan_source(sdk.common.log, "Nearby prefab source is unavailable", prism::base_ctrl_u::scan_nearby_kdop_items) &&
        scan_source(sdk.common.log, "Traffic light source is unavailable", prism::game_traffic_u::scan_patterns);

    auto next = std::make_unique<NavigationGameSession>(sdk,
        [route, read = std::move(read_sdk_route)] { return route ? read() : std::nullopt; },
        [lights, read = std::move(read_traffic_lights)] { return lights ? read() : std::nullopt; }, pipe_name, std::move(game));
    if (!next->start())
        return {};
    return next;
}

SCSAPI_RESULT scs_telemetry_init(scs_u32_t version, const scs_telemetry_init_params_t* params)
{
    if (version != SCS_TELEMETRY_VERSION_1_01)
        return SCS_RESULT_unsupported;
    const auto& sdk = *static_cast<const scs_telemetry_init_params_v101_t*>(params);
    try {
        if (!ets2la_plugin::supports_game_version(sdk.common.game_name))
            throw std::runtime_error("LinkEts2Nav.Game does not support this game version");
        auto game = std::make_shared<const link_ets2_nav::GameInfo>(link_ets2_nav::read_game_info(sdk, version));
        auto next = link_ets2_nav::start_navigation_game(sdk, read_route, read_lights,
            link_ets2_nav::NavigationGameSession::default_pipe_name, std::move(game));
        if (!next)
            return SCS_RESULT_generic_error;
        session = std::move(next);
        return SCS_RESULT_ok;
    }
    catch (const std::exception& error) {
        sdk.common.log(SCS_LOG_TYPE_error, error.what());
    }
    catch (...) {
        sdk.common.log(SCS_LOG_TYPE_error, "Unexpected LinkEts2Nav.Game initialization failure");
    }
    return SCS_RESULT_generic_error;
}

SCSAPI_VOID scs_telemetry_shutdown()
{
    session.reset();
}
