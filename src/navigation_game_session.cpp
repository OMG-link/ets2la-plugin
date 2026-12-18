#include "navigation_game_session.hpp"

#include <common/scssdk_telemetry_common_configs.h>
#include <algorithm>
#include <stdexcept>

#ifdef LINK_ETS2_NAV_GAME_PROBE
#include "navigation_game_probe_metrics.hpp"
#endif

namespace link_ets2_nav {
namespace {

static_assert(fields::Trailers == SCS_TELEMETRY_trailers_count);

constexpr scs_event_t events[] = {SCS_TELEMETRY_EVENT_configuration, SCS_TELEMETRY_EVENT_paused,
    SCS_TELEMETRY_EVENT_started, SCS_TELEMETRY_EVENT_frame_start, SCS_TELEMETRY_EVENT_gameplay,
    SCS_TELEMETRY_EVENT_frame_end};
const scs_value_t* attribute(const scs_named_value_t* attributes, std::string_view name,
    std::optional<scs_u32_t> index = std::nullopt)
{
    if (!attributes) return nullptr;
    for (auto item = attributes; item->name; ++item)
        if (name == item->name && (!index || item->index == *index))
            return &item->value;
    return nullptr;
}

Configuration copy_configuration(const scs_named_value_t* attributes, fields::ConfigScope scope)
{
    if (!attributes)
        return {true, nullptr};

    const auto wheel_count = attribute(attributes, SCS_TELEMETRY_CONFIG_ATTRIBUTE_wheel_count, SCS_U32_NIL);
    auto copied = std::make_shared<Attributes>();
    for (auto item = attributes; item->name; ++item) {
        const auto entries = fields::attributes();
        const auto field = std::find_if(entries.begin(), entries.end(), [&](const fields::Attribute& candidate) {
            return (candidate.scope & scope) != 0 && candidate.name == item->name;
        });
        if (field == entries.end())
            continue;

        const auto index = item->index;
        if (field->index_count == 0) {
            // Older SDKs can also report selector.count at index 0.
            if (field->name == "selector.count" && index == 0)
                continue;
            if (index != fields::SdkIndex)
                throw std::runtime_error("Unexpected index on scalar SCS configuration attribute");
        } else if (field->index_count == fields::ConfiguredWheels) {
            if (!wheel_count || wheel_count->type != SCS_VALUE_TYPE_u32 ||
                index == fields::SdkIndex || index >= wheel_count->value_u32.value)
                throw std::runtime_error("SCS wheel configuration index is outside its reported wheel count");
        } else if (index >= field->index_count) {
            throw std::runtime_error("SCS configuration attribute index is outside its SDK range");
        }

        if (!copied->emplace(AttributeKey{field->id, index}, fields::copy_value(field->type, item->value)).second)
            throw std::runtime_error("Duplicate SCS configuration attribute");
    }
    return {true, std::move(copied)};
}

template<class T>
StateList<T> reported_list(std::optional<std::vector<T>> items)
{
    return {true, items ? std::make_shared<const std::vector<T>>(std::move(*items)) : nullptr};
}

}

NavigationGameSession::NavigationGameSession(const scs_telemetry_init_params_v101_t& sdk,
    std::function<Route()> route, std::function<Lights()> lights, const wchar_t* pipe_name,
    std::shared_ptr<const GameInfo> game)
    : sdk_(sdk), route_(std::move(route)), lights_(std::move(lights)), pipe_name_(pipe_name), game_(std::move(game))
{
}

NavigationGameSession::~NavigationGameSession()
{
    while (registered_channels_ != 0) {
        const auto& channel = bindings_[--registered_channels_];
        sdk_.unregister_from_channel(channel.name.c_str(), channel.key.index, fields::sdk_type(channel.field->type));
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
    const auto bind = [&](const fields::Channel& field) {
        const bool trailer_channel = field.scope == fields::ChannelScope::Trailer;
        const auto trailer_count = trailer_channel ? fields::Trailers : 1;
        const auto index_count = field.index_count != 0 ? field.index_count : 1;
        for (std::uint8_t trailer = 0; trailer < trailer_count; ++trailer) {
            auto name = std::string(field.name);
            if (trailer_channel)
                name.insert(8, std::to_string(trailer) + ".");
            for (std::uint32_t index = 0; index < index_count; ++index)
                bindings_.push_back({this, {field.id, trailer, field.index_count != 0 ? index : SCS_U32_NIL}, &field, name});
        }
    };
    const fields::Channel* selector = nullptr;
    for (const auto& field : fields::channels()) {
        if (field.name == "truck.hshifter.select")
            selector = &field;
        else
            bind(field);
    }
    selector_bindings_ = bindings_.size();
    if (!selector)
        throw std::logic_error("Missing SCS h-shifter selector channel");
    bind(*selector);
    register_channels(selector_bindings_);
}

void NavigationGameSession::register_channels(std::size_t end)
{
    // The SDK retains these context addresses through unregister_from_channel.
    while (registered_channels_ < end) {
        auto& binding = bindings_[registered_channels_];
        if (sdk_.register_for_channel(binding.name.c_str(), binding.key.index, fields::sdk_type(binding.field->type),
                SCS_TELEMETRY_CHANNEL_FLAG_no_value, on_channel, &binding) != SCS_RESULT_ok)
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

SCSAPI_VOID NavigationGameSession::on_channel(scs_string_t, scs_u32_t,
    const scs_value_t* value, scs_context_t context) noexcept
{
    const auto& binding = *static_cast<const ChannelBinding*>(context);
    auto& session = *binding.session;
    if (session.failed_) return;
#ifdef LINK_ETS2_NAV_GAME_PROBE
    ++probe_metrics.channel_callbacks;
#endif
    try { session.channel(binding, value); }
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
    case SCS_TELEMETRY_EVENT_frame_start: {
        const auto& frame = *static_cast<const scs_telemetry_frame_start_t*>(info);
        sampled_.time = frame.simulation_time;
        sampled_.paused_time = frame.paused_simulation_time;
        sampled_.render_time = frame.render_time;
        break;
    }
    case SCS_TELEMETRY_EVENT_gameplay:
        gameplay(*static_cast<const scs_telemetry_gameplay_event_t*>(info));
        break;
    case SCS_TELEMETRY_EVENT_frame_end:
        frame_end();
        break;
    }
}

void NavigationGameSession::channel(const ChannelBinding& binding, const scs_value_t* value)
{
    auto report = value ? std::optional{fields::copy_value(binding.field->type, *value)} : std::nullopt;
    const auto previous = channels_->find(binding.key);
    if (previous != channels_->end() && previous->second == report)
        return;
    if (channels_.use_count() != 1)
        channels_ = std::make_shared<ChannelValues>(*channels_);
    channels_->insert_or_assign(binding.key, std::move(report));
}

void NavigationGameSession::configure(const scs_telemetry_configuration_t& configuration)
{
    const std::string_view id(configuration.id);
    if (id == SCS_TELEMETRY_CONFIG_job) {
        auto next = copy_configuration(configuration.attributes, fields::Job);
        if (!job_.known || !job_.value || !next.value || *job_.value != *next.value)
            job_ = std::move(next);
        return;
    }

    std::uint8_t slot;
    fields::ConfigScope scope;
    if (id == SCS_TELEMETRY_CONFIG_truck) {
        slot = truck_config;
        scope = fields::Truck;
    } else if (id == SCS_TELEMETRY_CONFIG_controls) {
        slot = controls_config;
        scope = fields::Controls;
    } else if (id == SCS_TELEMETRY_CONFIG_hshifter) {
        slot = shifter_config;
        scope = fields::Shifter;
        const auto count = attribute(configuration.attributes, "selector.count", SCS_U32_NIL);
        if (count) {
            if (count->type != SCS_VALUE_TYPE_u32 || count->value_u32.value > fields::Selectors)
                throw std::runtime_error("Invalid SCS h-shifter selector count");
            register_channels(selector_bindings_ + count->value_u32.value);
        }
    } else if (id == SCS_TELEMETRY_CONFIG_trailer && !numbered_first_trailer_) {
        slot = first_trailer_config;
        scope = fields::Trailer;
    } else if (id.starts_with("trailer.") && id.size() == 9 && id.back() >= '0' &&
            id.back() < '0' + fields::Trailers) {
        slot = first_trailer_config + static_cast<std::uint8_t>(id.back() - '0');
        if (slot == first_trailer_config) numbered_first_trailer_ = true;
        scope = fields::Trailer;
    } else {
        return;
    }
    auto next = copy_configuration(configuration.attributes, scope);
    auto& previous = vehicles_[slot];
    if (!previous.known || !previous.value || !next.value || *previous.value != *next.value)
        previous = std::move(next);
}

void NavigationGameSession::frame_end()
{
    NavigationState next{sampled_, vehicles_, {}, {}, game_, job_};
    next.telemetry.channels = channels_;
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

void NavigationGameSession::gameplay(const scs_telemetry_gameplay_event_t& event)
{
    std::uint8_t type = 0;
    std::vector<fields::Bytes> payload_fields;
    for (const auto& field : fields::event_fields()) {
        if (field.event != event.id) continue;
        type = field.type;
        const auto value = attribute(event.attributes, field.name);
        if (!value)
            throw std::runtime_error("A " + std::string(field.event) + " event is missing " + std::string(field.name));
        payload_fields.push_back(fields::copy_value(field.value_type, *value));
    }
    if (type == 0) return;

    const auto connection = poll();
    if (connection == GamePipeSender::Connection::listening)
        return;
    try {
        if (connection == GamePipeSender::Connection::new_connection)
            write_full_state();
        if (!transmitted_)
            return;
        send(type, encode_event(sampled_.time, payload_fields, committed_->telemetry));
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
