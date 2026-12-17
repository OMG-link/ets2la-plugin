#include "navigation_game_session.hpp"

#include <common/scssdk_telemetry_common_configs.h>
#include <common/scssdk_telemetry_common_gameplay_events.h>
#include <common/scssdk_telemetry_truck_common_channels.h>
#include <cstring>
#include <stdexcept>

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
        sender_.emplace(pipe_name_.c_str());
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
                SCS_TELEMETRY_CHANNEL_FLAG_each_frame | SCS_TELEMETRY_CHANNEL_FLAG_no_value,
                on_channel, this) != SCS_RESULT_ok)
            throw std::runtime_error("Could not register a navigation telemetry channel");
        ++registered_channels_;
    }
}

SCSAPI_VOID NavigationGameSession::on_event(scs_event_t event, const void* info, scs_context_t context) noexcept
{
    auto& session = *static_cast<NavigationGameSession*>(context);
    if (session.failed_) return;
    try { session.event(event, info); }
    catch (const std::exception& error) { session.stop_on_error(error.what()); }
    catch (...) { session.stop_on_error("Unexpected navigation telemetry event failure"); }
}

SCSAPI_VOID NavigationGameSession::on_channel(scs_string_t name, scs_u32_t,
    const scs_value_t* value, scs_context_t context) noexcept
{
    auto& session = *static_cast<NavigationGameSession*>(context);
    if (session.failed_) return;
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
        paused_ = event == SCS_TELEMETRY_EVENT_paused;
        publish({{paused_ ? TelemetryStatus::paused : TelemetryStatus::waiting}, state_.truck, {}, {}});
        break;
    case SCS_TELEMETRY_EVENT_frame_start:
        simulation_time_ = static_cast<const scs_telemetry_frame_start_t*>(info)->simulation_time;
        placement_.reset();
        speed_.reset();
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
        placement_.reset();
        if (value) placement_ = value->value_dplacement;
    } else {
        speed_.reset();
        if (value) speed_ = value->value_float.value;
    }
}

void NavigationGameSession::configure(const scs_telemetry_configuration_t& configuration)
{
    if (std::strcmp(configuration.id, SCS_TELEMETRY_CONFIG_truck) != 0)
        return;

    NavigationState next{{paused_ ? TelemetryStatus::paused : TelemetryStatus::waiting}, {}, {}, {}};
    if (!configuration.attributes->name)
        next.truck.emplace();
    else if (const auto name = attribute(configuration.attributes, SCS_TELEMETRY_CONFIG_ATTRIBUTE_name,
            SCS_VALUE_TYPE_string); name && name->value_string.value)
        next.truck.emplace(name->value_string.value);
    publish(std::move(next));
}

void NavigationGameSession::frame_end()
{
    if (paused_) {
        if (poll() == GamePipeSender::Connection::new_connection)
            send(full_state_type, encode_state(state_));
        return;
    }

    Telemetry telemetry{TelemetryStatus::waiting};
    if (placement_ && speed_) {
        const auto& position = placement_->position;
        telemetry = {TelemetryStatus::sampled, simulation_time_, position.x, position.y, position.z,
            placement_->orientation.heading, *speed_};
    }
    publish({telemetry, state_.truck, route_(), lights_()});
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
        if (connection == GamePipeSender::Connection::new_connection &&
                !send(full_state_type, encode_state(state_)))
            return;
        const auto payload = encode_fine(simulation_time_, amount->value_s64.value,
            offence->value_string.value, state_.telemetry);
        send(fine_type, payload);
    }
    catch (const std::length_error& error) {
        log(error.what());
        sender_.reset();
    }
}

void NavigationGameSession::publish(NavigationState next)
{
    const auto mask = state_changes(state_, next);
    state_ = std::move(next);
    if (mask == 0) {
        if (poll() == GamePipeSender::Connection::new_connection)
            send(full_state_type, encode_state(state_));
        return;
    }

    bool full_fits = false;
    try {
        const auto full = encode_state(state_);
        full_fits = true;
        state_too_large_ = false;
        switch (poll()) {
        case GamePipeSender::Connection::new_connection:
            send(full_state_type, full);
            break;
        case GamePipeSender::Connection::connected:
            send(state_update_type, encode_state(state_, mask));
            break;
        case GamePipeSender::Connection::listening:
            break;
        }
    }
    catch (const std::length_error& error) {
        if (!state_too_large_) log(error.what());
        state_too_large_ = !full_fits;
        sender_.reset();
    }
}

GamePipeSender::Connection NavigationGameSession::poll()
{
    if (state_too_large_)
        return GamePipeSender::Connection::listening;
    if (!sender_)
        sender_.emplace(pipe_name_.c_str());
    return sender_->poll_connection();
}

bool NavigationGameSession::send(std::uint8_t type, const std::vector<std::uint8_t>& payload)
{
    return sender_->send(type, payload.data(), payload.size()) == GamePipeSender::SendResult::written;
}

void NavigationGameSession::stop_on_error(const char* reason) noexcept
{
    failed_ = true;
    sender_.reset();
    log(reason);
}

void NavigationGameSession::log(const char* reason) const noexcept
{
    sdk_.common.log(SCS_LOG_TYPE_error, reason);
}

}
