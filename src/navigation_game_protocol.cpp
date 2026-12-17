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
constexpr std::uint8_t telemetry_bit = 1, truck_bit = 2, route_bit = 4, lights_bit = 8;
constexpr std::size_t max_payload = GamePipeSender::max_message_size - 2;
constexpr std::size_t route_item_size = 16, light_item_size = 37, owned_light_extra = 12, light_patch_size = 10;
static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(float) == 4 && sizeof(double) == 8);

std::uint16_t text_size(const std::string& text, bool nullable)
{
    if (text.size() > unavailable || (nullable && text.size() == unavailable))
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

struct TelemetryFields {
    bool time, paused, placement, speed;

    std::uint16_t count() const
    {
        return static_cast<std::uint16_t>(time + paused + placement + speed);
    }

    std::size_t size(const Telemetry& current) const
    {
        return 2 + 2 * count() + (time ? 8 : 0) + (paused ? 1 : 0)
            + (placement && current.placement.value ? 28 : 0) + (speed && current.speed.value ? 4 : 0);
    }
};

TelemetryFields full_telemetry(const Telemetry& value)
{
    return {true, true, value.placement.known, value.speed.known};
}

TelemetryFields changed_telemetry(const Telemetry& previous, const Telemetry& next)
{
    return {previous.time != next.time, previous.paused != next.paused,
        next.placement.known && previous.placement != next.placement,
        next.speed.known && previous.speed != next.speed};
}

class Writer {
public:
    template<typename T>
    void number(T value)
    {
        append(reinterpret_cast<const std::uint8_t*>(&value), sizeof(value));
    }

    void text(const std::string& value, bool nullable)
    {
        const auto count = text_size(value, nullable);
        if (count != 0 && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                value.data(), count, nullptr, 0) == 0)
            throw std::runtime_error("Game message text is not valid UTF-8");
        number(count);
        append(reinterpret_cast<const std::uint8_t*>(value.data()), count);
    }

    void telemetry(const Telemetry& sample, TelemetryFields fields)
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
        if (fields.placement) {
            const auto& placement = sample.placement.value;
            number<std::uint16_t>(placement ? 3 : missing_field | 3);
            if (placement) {
                number(placement->x);
                number(placement->y);
                number(placement->z);
                number(placement->heading);
            }
        }
        if (fields.speed) {
            const auto& speed = sample.speed.value;
            number<std::uint16_t>(speed ? 4 : missing_field | 4);
            if (speed) number(*speed);
        }
    }

    void truck(const Reported<std::optional<std::string>>& value)
    {
        if (value.value) text(*value.value, true);
        else number(unavailable);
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
    std::size_t size = 1 + full_telemetry(state.telemetry).size(state.telemetry);
    if (state.truck.known)
        size += 2 + (state.truck.value ? text_size(*state.truck.value, true) : 0);
    if (state.route.known)
        size += 2 + (state.route.value ? list_count(state.route) * route_item_size : 0);
    if (state.lights.known)
        size += lights_size(state.lights);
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
    if (state.truck.known) groups |= truck_bit;
    if (state.route.known) groups |= route_bit;
    if (state.lights.known) groups |= lights_bit;

    Writer writer;
    writer.number(groups);
    writer.telemetry(state.telemetry, full_telemetry(state.telemetry));
    if (groups & truck_bit) writer.truck(state.truck);
    if (groups & route_bit) writer.route(state.route);
    if (groups & lights_bit) writer.lights(state.lights);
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
    if (state.truck.known && previous.truck != state.truck) groups |= truck_bit;
    if (route) groups |= route_bit;
    if (lights.changed) groups |= lights_bit;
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
    if (groups & truck_bit) writer.truck(state.truck);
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
    return std::move(writer.bytes);
}

std::vector<std::uint8_t> encode_fine(std::uint64_t time, std::int64_t amount,
    const std::string& offence, const Telemetry& telemetry)
{
#ifdef LINK_ETS2_NAV_GAME_PROBE
    const ProbeTimer timing(probe_metrics.encode_ns);
#endif
    Writer writer;
    writer.number(time);
    writer.number(amount);
    writer.text(offence, false);
    writer.telemetry(telemetry, full_telemetry(telemetry));
    return std::move(writer.bytes);
}

}