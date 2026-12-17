#include "navigation_game_session.hpp"

#include <common/scssdk_telemetry_common_configs.h>
#include <common/scssdk_telemetry_common_gameplay_events.h>
#include <common/scssdk_telemetry_truck_common_channels.h>
#include <cstring>
#include <stdexcept>

#ifdef LINK_ETS2_NAV_GAME_PROBE
#include "navigation_game_probe_metrics.hpp"
#endif

namespace link_ets2_nav {
namespace {

constexpr scs_event_t events[] = {SCS_TELEMETRY_EVENT_configuration, SCS_TELEMETRY_EVENT_paused,
    SCS_TELEMETRY_EVENT_started, SCS_TELEMETRY_EVENT_frame_start, SCS_TELEMETRY_EVENT_gameplay,
    SCS_TELEMETRY_EVENT_frame_end};
constexpr struct Channel { scs_string_t name; scs_value_type_t type; } channels[] = {
    {SCS_TELEMETRY_TRUCK_CHANNEL_world_placement, SCS_VALUE_TYPE_dplacement},
    {SCS_TELEMETRY_TRUCK_CHANNEL_speed, SCS_VALUE_TYPE_float}
};

const scs_value_t* attribute(const scs_named_value_t* attributes, const char* name, scs_value_type_t type)
{
    for (auto item = attributes; item->name; ++item)
        if (std::strcmp(item->name, name) == 0)
            return item->value.type == type ? &item->value : nullptr;
    return nullptr;
}

template<class T>
StateList<T> reported_list(std::optional<std::vector<T>> items)
{
    return {true, items ? std::make_shared<const std::vector<T>>(std::move(*items)) : nullptr};
}

}

NavigationGameSession::NavigationGameSession(const scs_telemetry_init_params_v101_t& sdk,
    std::function<Route()> route, std::function<Lights()> lights, const wchar_t* pipe_name)
    : sdk_(sdk), route_(std::move(route)), lights_(std::move(lights)), pipe_name_(pipe_name)
{
}

NavigationGameSession::~NavigationGameSession()
{
    while (registered_channels_ != 0) {
        const auto& channel = channels[--registered_channels_];
        sdk_.unregister_from_channel(channel.name, SCS_U32_NIL, channel.type);
    }
    while (registered_events_ != 0)
        sdk_.unregister_from_event(events[--registered_events_]);
}

bool NavigationGameSession::start() noexcept
{
    try {
        register_callbacks();
        return true;
    }
    catch (const std::exception& error) { stop_on_error(error.what()); }
    catch (...) { stop_on_error("Unexpected navigation telemetry registration failure"); }
    return false;
}

void NavigationGameSession::register_callbacks()
{
    for (const auto event : events) {
        if (sdk_.register_for_event(event, on_event, this) != SCS_RESULT_ok)
            throw std::runtime_error("Could not register a navigation telemetry event");
        ++registered_events_;
    }
    for (const auto& channel : channels) {
        if (sdk_.register_for_channel(channel.name, SCS_U32_NIL, channel.type,
                SCS_TELEMETRY_CHANNEL_FLAG_no_value,
                on_channel, this) != SCS_RESULT_ok)
            throw std::runtime_error("Could not register a navigation telemetry channel");
        ++registered_channels_;
    }
}

SCSAPI_VOID NavigationGameSession::on_event(scs_event_t event, const void* info, scs_context_t context) noexcept
{
    auto& session = *static_cast<NavigationGameSession*>(context);
    if (session.failed_) return;
#ifdef LINK_ETS2_NAV_GAME_PROBE
    ++probe_metrics.event_callbacks;
#endif
    try { session.event(event, info); }
    catch (const std::exception& error) { session.stop_on_error(error.what()); }
    catch (...) { session.stop_on_error("Unexpected navigation telemetry event failure"); }
}

SCSAPI_VOID NavigationGameSession::on_channel(scs_string_t name, scs_u32_t,
    const scs_value_t* value, scs_context_t context) noexcept
{
    auto& session = *static_cast<NavigationGameSession*>(context);
    if (session.failed_) return;
#ifdef LINK_ETS2_NAV_GAME_PROBE
    ++probe_metrics.channel_callbacks;
#endif
    try { session.channel(name, value); }
    catch (const std::exception& error) { session.stop_on_error(error.what()); }
    catch (...) { session.stop_on_error("Unexpected navigation telemetry channel failure"); }
}

void NavigationGameSession::event(scs_event_t event, const void* info)
{
    switch (event) {
    case SCS_TELEMETRY_EVENT_configuration:
        configure(*static_cast<const scs_telemetry_configuration_t*>(info));
        break;
    case SCS_TELEMETRY_EVENT_paused:
    case SCS_TELEMETRY_EVENT_started:
        sampled_.paused = event == SCS_TELEMETRY_EVENT_paused;
        break;
    case SCS_TELEMETRY_EVENT_frame_start:
        sampled_.time = static_cast<const scs_telemetry_frame_start_t*>(info)->simulation_time;
        break;
    case SCS_TELEMETRY_EVENT_gameplay:
        fine(*static_cast<const scs_telemetry_gameplay_event_t*>(info));
        break;
    case SCS_TELEMETRY_EVENT_frame_end:
        frame_end();
        break;
    }
}

void NavigationGameSession::channel(scs_string_t name, const scs_value_t* value)
{
    if (std::strcmp(name, SCS_TELEMETRY_TRUCK_CHANNEL_world_placement) == 0) {
        sampled_.placement = {true, std::nullopt};
        if (value) {
            const auto& placement = value->value_dplacement;
            sampled_.placement.value = Placement{placement.position.x, placement.position.y,
                placement.position.z, placement.orientation.heading};
        }
    } else {
        sampled_.speed = {true, value ? std::optional{value->value_float.value} : std::nullopt};
    }
}

void NavigationGameSession::configure(const scs_telemetry_configuration_t& configuration)
{
    if (std::strcmp(configuration.id, SCS_TELEMETRY_CONFIG_truck) != 0)
        return;

    truck_ = {true, std::nullopt};
    if (!configuration.attributes->name)
        truck_.value.emplace();
    else if (const auto name = attribute(configuration.attributes, SCS_TELEMETRY_CONFIG_ATTRIBUTE_name,
            SCS_VALUE_TYPE_string); name && name->value_string.value)
        truck_.value.emplace(name->value_string.value);
}

void NavigationGameSession::frame_end()
{
    NavigationState next{sampled_, truck_, {}, {}};
    if (sampled_.paused) {
        if (committed_) {
            next.route = committed_->route;
            next.lights = committed_->lights;
        }
    } else {
#ifdef LINK_ETS2_NAV_GAME_PROBE
        const ProbeTimer timing(probe_metrics.collect_ns);
#endif
        next.route = reported_list(route_());
        next.lights = reported_list(lights_());
    }
    publish(std::move(next));
}

void NavigationGameSession::fine(const scs_telemetry_gameplay_event_t& gameplay)
{
    if (std::strcmp(gameplay.id, SCS_TELEMETRY_GAMEPLAY_EVENT_player_fined) != 0)
        return;
    const auto amount = attribute(gameplay.attributes, SCS_TELEMETRY_GAMEPLAY_EVENT_ATTRIBUTE_fine_amount,
        SCS_VALUE_TYPE_s64);
    const auto offence = attribute(gameplay.attributes, SCS_TELEMETRY_GAMEPLAY_EVENT_ATTRIBUTE_fine_offence,
        SCS_VALUE_TYPE_string);
    if (!amount || !offence || !offence->value_string.value)
        throw std::runtime_error("A player.fined event is missing fine.amount or fine.offence");

    const auto connection = poll();
    if (connection == GamePipeSender::Connection::listening)
        return;
    try {
        if (connection == GamePipeSender::Connection::new_connection)
            write_full_state();
        if (!transmitted_)
            return;
        const auto payload = encode_fine(sampled_.time, amount->value_s64.value,
            offence->value_string.value, committed_->telemetry);
        send(fine_type, payload);
    }
    catch (const std::length_error& error) {
        log(error.what());
        close_pipe();
    }
}

void NavigationGameSession::publish(NavigationState next)
{
    committed_ = std::move(next);
    try {
        require_full_state_fits(*committed_);
    }
    catch (const std::length_error& error) {
        if (!state_too_large_) log(error.what());
        state_too_large_ = true;
        close_pipe();
        return;
    }
    state_too_large_ = false;

    try {
        const auto connection = poll();
        if (connection == GamePipeSender::Connection::new_connection) {
            write_full_state();
        } else if (connection == GamePipeSender::Connection::connected && transmitted_) {
            const auto payload = encode_update(*transmitted_, *committed_);
            if (!payload.empty() && send(state_update_type, payload))
                transmitted_ = committed_;
        }
    }
    catch (const std::length_error& error) {
        log(error.what());
        close_pipe();
    }
}

GamePipeSender::Connection NavigationGameSession::poll()
{
    if (!committed_ || state_too_large_)
        return GamePipeSender::Connection::listening;
    if (!sender_)
        sender_.emplace(pipe_name_.c_str());
    const auto connection = sender_->poll_connection();
    if (connection != GamePipeSender::Connection::connected)
        transmitted_.reset();
    return connection;
}

void NavigationGameSession::write_full_state()
{
    if (send(full_state_type, encode_full_state(*committed_)))
        transmitted_ = committed_;
}

bool NavigationGameSession::send(std::uint8_t type, const std::vector<std::uint8_t>& payload)
{
    if (sender_->send(type, payload.data(), payload.size()) != GamePipeSender::SendResult::written) {
        transmitted_.reset();
        return false;
    }
#ifdef LINK_ETS2_NAV_GAME_PROBE
    probe_metrics.sent_bytes += payload.size() + 2;
#endif
    return true;
}

void NavigationGameSession::close_pipe() noexcept
{
    sender_.reset();
    transmitted_.reset();
}

void NavigationGameSession::stop_on_error(const char* reason) noexcept
{
    failed_ = true;
    close_pipe();
    log(reason);
}

void NavigationGameSession::log(const char* reason) const noexcept
{
    sdk_.common.log(SCS_LOG_TYPE_error, reason);
}

}
