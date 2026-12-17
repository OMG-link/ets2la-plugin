#pragma once

#include "game_pipe_sender.hpp"
#include "navigation_game_protocol.hpp"

#include <scssdk_telemetry.h>
#include <functional>
#include <memory>

namespace link_ets2_nav {

class NavigationGameSession {
public:
    static constexpr wchar_t default_pipe_name[] = LR"(\\.\pipe\LinkEts2Nav.Game)";

    NavigationGameSession(const scs_telemetry_init_params_v101_t& sdk,
        std::function<Route()> route, std::function<Lights()> lights,
        const wchar_t* pipe_name = default_pipe_name);
    ~NavigationGameSession();

    bool start() noexcept;

private:
    static SCSAPI_VOID on_event(scs_event_t event, const void* info, scs_context_t context) noexcept;
    static SCSAPI_VOID on_channel(scs_string_t name, scs_u32_t index,
        const scs_value_t* value, scs_context_t context) noexcept;
    void event(scs_event_t event, const void* info);
    void register_callbacks();
    void channel(scs_string_t name, const scs_value_t* value);
    void configure(const scs_telemetry_configuration_t& configuration);
    void frame_end();
    void fine(const scs_telemetry_gameplay_event_t& gameplay);
    void publish(NavigationState next);
    GamePipeSender::Connection poll();
    void write_full_state();
    bool send(std::uint8_t type, const std::vector<std::uint8_t>& payload);
    void close_pipe() noexcept;
    void stop_on_error(const char* reason) noexcept;
    void log(const char* reason) const noexcept;

    const scs_telemetry_init_params_v101_t sdk_;
    const std::function<Route()> route_;
    const std::function<Lights()> lights_;
    const std::wstring pipe_name_;
    std::optional<GamePipeSender> sender_;
    std::optional<NavigationState> committed_;
    std::optional<NavigationState> transmitted_;
    Telemetry sampled_;
    Reported<std::optional<std::string>> truck_;
    std::size_t registered_events_ = 0;
    std::size_t registered_channels_ = 0;
    bool failed_ = false;
    bool state_too_large_ = false;
};

std::unique_ptr<NavigationGameSession> start_navigation_game(const scs_telemetry_init_params_v101_t& sdk,
    std::function<Route()> route, std::function<Lights()> lights,
    const wchar_t* pipe_name = NavigationGameSession::default_pipe_name);

}
