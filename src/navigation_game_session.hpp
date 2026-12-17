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
        const wchar_t* pipe_name = default_pipe_name, std::shared_ptr<const GameInfo> game = {});
    ~NavigationGameSession();

    bool start() noexcept;

private:
    struct ChannelBinding {
        NavigationGameSession* session;
        ChannelKey key;
        const fields::Channel* field;
        std::string name;
    };

    static SCSAPI_VOID on_event(scs_event_t event, const void* info, scs_context_t context) noexcept;
    static SCSAPI_VOID on_channel(scs_string_t name, scs_u32_t index,
        const scs_value_t* value, scs_context_t context) noexcept;
    void event(scs_event_t event, const void* info);
    void register_callbacks();
    void register_channels(std::size_t end);
    void channel(const ChannelBinding& binding, const scs_value_t* value);
    void configure(const scs_telemetry_configuration_t& configuration);
    void frame_end();
    void gameplay(const scs_telemetry_gameplay_event_t& event);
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
    const std::shared_ptr<const GameInfo> game_;
    std::optional<GamePipeSender> sender_;
    std::optional<NavigationState> committed_;
    std::optional<NavigationState> transmitted_;
    Telemetry sampled_;
    std::shared_ptr<ChannelValues> channels_ = std::make_shared<ChannelValues>();
    VehicleConfigurations vehicles_{};
    Configuration job_{};
    std::vector<ChannelBinding> bindings_;
    std::size_t registered_events_ = 0;
    std::size_t registered_channels_ = 0;
    std::size_t selector_bindings_ = 0;
    bool failed_ = false;
    bool state_too_large_ = false;
    bool numbered_first_trailer_ = false;
};

std::unique_ptr<NavigationGameSession> start_navigation_game(const scs_telemetry_init_params_v101_t& sdk,
    std::function<Route()> route, std::function<Lights()> lights,
    const wchar_t* pipe_name = NavigationGameSession::default_pipe_name,
    std::shared_ptr<const GameInfo> game = {});

}
