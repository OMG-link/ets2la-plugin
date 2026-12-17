#include "navigation_game_protocol.hpp"
#include "game_pipe_sender.hpp"

#include <algorithm>
#include <bit>
#include <limits>
#include <stdexcept>
#include <tuple>

#ifdef LINK_ETS2_NAV_GAME_PROBE
#include "navigation_game_probe_metrics.hpp"
#endif

namespace link_ets2_nav {
namespace {

constexpr auto unavailable = (std::numeric_limits<std::uint16_t>::max)();
constexpr std::uint16_t missing_field = 0x8000;
constexpr std::uint8_t telemetry_bit = 1, vehicle_bit = 2, route_bit = 4, lights_bit = 8;
constexpr std::uint8_t game_bit = 16, job_bit = 32;
constexpr std::size_t max_payload = GamePipeSender::max_message_size - 2;
constexpr std::size_t route_item_size = 16, light_item_size = 37, owned_light_extra = 12, light_patch_size = 10;
static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(float) == 4 && sizeof(double) == 8);

std::uint16_t text_size(const std::string& text)
{
    if (text.size() > unavailable)
        throw std::length_error("Game message text exceeds its UTF-8 byte limit");
    return static_cast<std::uint16_t>(text.size());
}

template<class T>
std::uint16_t list_count(const StateList<T>& list)
{
    if (!list.value)
        return unavailable;
    if (list.value->size() >= unavailable)
        throw std::length_error("Game message list exceeds its item limit");
    return static_cast<std::uint16_t>(list.value->size());
}

const ChannelValues& channel_values(const Telemetry& value)
{
    static const ChannelValues empty;
    return value.channels ? *value.channels : empty;
}

std::size_t channel_entry_size(const ChannelValues::value_type& item)
{
    const auto& field = fields::channel(item.first.id);
    return 2 + (field.scope == fields::ChannelScope::Trailer ? 1 : 0)
        + (field.index_count != 0 ? 4 : 0) + (item.second ? item.second->size() : 0);
}

struct TelemetryFields {
    bool time, paused, paused_time, render_time;
    std::vector<const ChannelValues::value_type*> channels;

    std::uint16_t count() const
    {
        return static_cast<std::uint16_t>(time + paused + paused_time + render_time + channels.size());
    }
};

TelemetryFields full_telemetry(const Telemetry& value)
{
    TelemetryFields result{true, true, true, true, {}};
    result.channels.reserve(channel_values(value).size());
    for (const auto& item : channel_values(value))
        result.channels.push_back(&item);
    return result;
}

TelemetryFields changed_telemetry(const Telemetry& previous, const Telemetry& next)
{
    TelemetryFields result{previous.time != next.time, previous.paused != next.paused,
        previous.paused_time != next.paused_time, previous.render_time != next.render_time, {}};
    if (previous.channels != next.channels) {
        const auto& old = channel_values(previous);
        auto prior = old.begin();
        for (const auto& item : channel_values(next)) {
            while (prior != old.end() && prior->first < item.first)
                ++prior;
            if (prior == old.end() || prior->first != item.first || prior->second != item.second)
                result.channels.push_back(&item);
        }
    }
    return result;
}

bool has_vehicle_config(const VehicleConfigurations& values)
{
    return std::any_of(values.begin(), values.end(), [](const Configuration& entry) { return entry.known; });
}

bool same_configuration(const Configuration& old, const Configuration& next)
{
    return old == next || (old.value && next.value && *old.value == *next.value);
}

std::size_t attribute_count(const Configuration& configuration)
{
    if (!configuration.value)
        return unavailable;
    if (configuration.value->size() >= unavailable)
        throw std::length_error("Game configuration exceeds its attribute limit");
    return configuration.value->size();
}

std::size_t configuration_size(const Configuration& configuration)
{
    std::size_t size = 2;
    if (configuration.value) {
        attribute_count(configuration);
        for (const auto& [key, value] : *configuration.value) {
            if (value.size() > static_cast<std::size_t>(unavailable) + 2)
                throw std::length_error("Game message text exceeds its UTF-8 byte limit");
            size += 1 + (key.index == fields::SdkIndex ? 0 : 4) + value.size();
        }
    }
    return size;
}

class Writer {
public:
    template<typename T>
    void number(T value)
    {
        append(reinterpret_cast<const std::uint8_t*>(&value), sizeof(value));
    }

    void text(const std::string& value)
    {
        const auto count = text_size(value);
        fields::validate_text(value);
        number(count);
        append(reinterpret_cast<const std::uint8_t*>(value.data()), count);
    }

    void raw(const fields::Bytes& value) { append(value.data(), value.size()); }

    void telemetry(const Telemetry& sample, const TelemetryFields& fields)
    {
        number(fields.count());
        if (fields.time) {
            number<std::uint16_t>(1);
            number(sample.time);
        }
        if (fields.paused) {
            number<std::uint16_t>(2);
            number(static_cast<std::uint8_t>(sample.paused));
        }
        auto item = fields.channels.begin();
        while (item != fields.channels.end() && (*item)->first.id < 5)
            channel_entry(**item++);
        if (fields.paused_time) {
            number<std::uint16_t>(5);
            number(sample.paused_time);
        }
        if (fields.render_time) {
            number<std::uint16_t>(6);
            number(sample.render_time);
        }
        while (item != fields.channels.end())
            channel_entry(**item++);
    }

    void vehicles(const VehicleConfigurations& values)
    {
        const auto count = std::count_if(values.begin(), values.end(), [](const Configuration& entry) { return entry.known; });
        number(static_cast<std::uint8_t>(count));
        for (std::uint8_t id = 0; id < values.size(); ++id)
            if (values[id].known) {
                number(id);
                configuration(values[id]);
            }
    }

    void configuration(const Configuration& value)
    {
        number(static_cast<std::uint16_t>(attribute_count(value)));
        if (value.value)
            for (const auto& [key, bytes] : *value.value) {
                number(key.id);
                if (key.index != fields::SdkIndex) number(key.index);
                raw(bytes);
            }
    }

    void game(const GameInfo& info)
    {
        text(info.id);
        text(info.version);
        text(info.executable);
        text(info.installation);
        text(info.user_directory);
        text(info.plugin_version);
        number(info.sdk_version);
        number(info.game_telemetry_version);
    }

    void route(const StateList<RouteNode>& value)
    {
        number(list_count(value));
        if (value.value)
            for (const auto& node : *value.value) {
                number(node.uid);
                number(node.distance);
                number(node.time);
            }
    }

    void light_value(const Light& light)
    {
        number(light.state);
        number(light.time);
    }

    void lights(const StateList<Light>& value)
    {
        number(list_count(value));
        if (value.value)
            for (const auto& light : *value.value) {
                number(static_cast<std::uint8_t>(light.identity.has_value()));
                if (light.identity) {
                    number(light.identity->prefab_uid);
                    number(light.identity->id);
                }
                number(light.x);
                number(light.y);
                number(light.z);
                number(light.qx);
                number(light.qy);
                number(light.qz);
                number(light.qw);
                light_value(light);
            }
    }

    std::vector<std::uint8_t> bytes;

private:
    void channel_entry(const ChannelValues::value_type& item)
    {
        const auto& [key, value] = item;
        const auto& field = fields::channel(key.id);
        number(static_cast<std::uint16_t>(key.id | (value ? 0 : missing_field)));
        if (field.scope == fields::ChannelScope::Trailer) number(key.trailer);
        if (field.index_count != 0) number(key.index);
        if (value) raw(*value);
    }

    void append(const std::uint8_t* data, std::size_t count)
    {
        if (count > max_payload - bytes.size())
            throw std::length_error("Game pipe message exceeds 128 KiB");
        bytes.insert(bytes.end(), data, data + count);
    }
};

std::size_t lights_size(const StateList<Light>& lights)
{
    const auto count = list_count(lights);
    if (!lights.value)
        return 2;
    const auto owned = std::count_if(lights.value->begin(), lights.value->end(),
        [](const Light& light) { return light.identity.has_value(); });
    return 2 + count * light_item_size + owned * owned_light_extra;
}

bool same_light_position(const Light& first, const Light& second)
{
    return std::tie(first.identity, first.x, first.y, first.z, first.qx, first.qy, first.qz, first.qw)
        == std::tie(second.identity, second.x, second.y, second.z, second.qx, second.qy, second.qz, second.qw);
}

struct LightChange {
    bool changed = false;
    std::vector<std::uint16_t> indices;
};

LightChange light_changes(const StateList<Light>& old, const StateList<Light>& next)
{
    if (!next.known || old == next)
        return {};
    if (!old.value || !next.value || old.value->size() != next.value->size())
        return {true, {}};

    LightChange result;
    for (std::size_t i = 0; i < next.value->size(); ++i) {
        const auto& before = (*old.value)[i];
        const auto& after = (*next.value)[i];
        if (!same_light_position(before, after))
            return {true, {}};
        if (before.state != after.state || before.time != after.time)
            result.indices.push_back(static_cast<std::uint16_t>(i));
    }
    result.changed = !result.indices.empty();
    if (2 + result.indices.size() * light_patch_size >= lights_size(next))
        result.indices.clear();
    return result;
}

bool route_changed(const StateList<RouteNode>& old, const StateList<RouteNode>& next)
{
    return next.known && old != next &&
        (!old.value || !next.value || *old.value != *next.value);
}

std::uint16_t route_prefix(const StateList<RouteNode>& old, const StateList<RouteNode>& next)
{
    if (!old.value || !next.value || next.value->empty() || next.value->size() >= old.value->size())
        return 0;
    const auto removed = old.value->size() - next.value->size();
    if (!std::equal(next.value->begin(), next.value->end(), old.value->begin() + removed))
        return 0;
    return static_cast<std::uint16_t>(removed);
}

}

void require_full_state_fits(const NavigationState& state)
{
    std::size_t size = 1 + 2 + 3 * (2 + 8) + 2 + 1;
    for (const auto& item : channel_values(state.telemetry))
        size += channel_entry_size(item);
    if (has_vehicle_config(state.vehicles)) {
        ++size;
        for (const auto& configuration : state.vehicles)
            if (configuration.known)
                size += 1 + configuration_size(configuration);
    }
    if (state.route.known)
        size += 2 + (state.route.value ? list_count(state.route) * route_item_size : 0);
    if (state.lights.known)
        size += lights_size(state.lights);
    if (state.game) {
        size += 8;
        for (const auto* text : {&state.game->id, &state.game->version, &state.game->executable,
                &state.game->installation, &state.game->user_directory, &state.game->plugin_version})
            size += 2 + text_size(*text);
    }
    if (state.job.known)
        size += configuration_size(state.job);
    if (size > max_payload)
        throw std::length_error("Game pipe message exceeds 128 KiB");
}

std::vector<std::uint8_t> encode_full_state(const NavigationState& state)
{
#ifdef LINK_ETS2_NAV_GAME_PROBE
    ++probe_metrics.full_encodes;
    const ProbeTimer timing(probe_metrics.encode_ns);
#endif
    std::uint8_t groups = telemetry_bit;
    if (has_vehicle_config(state.vehicles)) groups |= vehicle_bit;
    if (state.route.known) groups |= route_bit;
    if (state.lights.known) groups |= lights_bit;
    if (state.game) groups |= game_bit;
    if (state.job.known) groups |= job_bit;

    Writer writer;
    writer.number(groups);
    writer.telemetry(state.telemetry, full_telemetry(state.telemetry));
    if (groups & vehicle_bit) writer.vehicles(state.vehicles);
    if (groups & route_bit) writer.route(state.route);
    if (groups & lights_bit) writer.lights(state.lights);
    if (groups & game_bit) writer.game(*state.game);
    if (groups & job_bit) writer.configuration(state.job);
    return std::move(writer.bytes);
}

std::vector<std::uint8_t> encode_update(const NavigationState& previous, const NavigationState& state)
{
#ifdef LINK_ETS2_NAV_GAME_PROBE
    const ProbeTimer timing(probe_metrics.encode_ns);
#endif
    const auto fields = changed_telemetry(previous.telemetry, state.telemetry);
    const bool route = route_changed(previous.route, state.route);
    const auto lights = light_changes(previous.lights, state.lights);
    std::uint8_t groups = 0;
    if (fields.count() != 0) groups |= telemetry_bit;
    if (!std::equal(previous.vehicles.begin(), previous.vehicles.end(), state.vehicles.begin(), same_configuration))
        groups |= vehicle_bit;
    if (route) groups |= route_bit;
    if (lights.changed) groups |= lights_bit;
    if (state.game && previous.game != state.game) groups |= game_bit;
    if (state.job.known && !same_configuration(previous.job, state.job)) groups |= job_bit;
    if (groups == 0)
        return {};

#ifdef LINK_ETS2_NAV_GAME_PROBE
    ++probe_metrics.update_encodes;
#endif
    const auto removed = route ? route_prefix(previous.route, state.route) : 0;
    const bool light_patch = !lights.indices.empty();
    Writer writer;
    writer.number(groups);
    writer.number(static_cast<std::uint8_t>((removed ? route_bit : 0) | (light_patch ? lights_bit : 0)));
    if (groups & telemetry_bit) writer.telemetry(state.telemetry, fields);
    if (groups & vehicle_bit) writer.vehicles(state.vehicles);
    if (groups & route_bit) {
        if (removed) writer.number(static_cast<std::uint16_t>(removed));
        else writer.route(state.route);
    }
    if (groups & lights_bit) {
        if (light_patch) {
            writer.number(static_cast<std::uint16_t>(lights.indices.size()));
            for (const auto index : lights.indices) {
                writer.number(index);
                writer.light_value((*state.lights.value)[index]);
            }
        } else {
            writer.lights(state.lights);
        }
    }
    if (groups & game_bit) writer.game(*state.game);
    if (groups & job_bit) writer.configuration(state.job);
    return std::move(writer.bytes);
}

std::vector<std::uint8_t> encode_event(std::uint64_t time,
    std::span<const fields::Bytes> attributes, const Telemetry& telemetry)
{
#ifdef LINK_ETS2_NAV_GAME_PROBE
    const ProbeTimer timing(probe_metrics.encode_ns);
#endif
    Writer writer;
    writer.number(time);
    for (const auto& attribute : attributes) {
        if (attribute.size() > static_cast<std::size_t>(unavailable) + 2)
            throw std::length_error("Game message text exceeds its UTF-8 byte limit");
        writer.raw(attribute);
    }
    writer.telemetry(telemetry, full_telemetry(telemetry));
    return std::move(writer.bytes);
}

}
