#include "navigation_game_protocol.hpp"
#include "game_pipe_sender.hpp"

#include <bit>
#include <limits>
#include <stdexcept>

namespace link_ets2_nav {
namespace {

constexpr auto unavailable = (std::numeric_limits<std::uint16_t>::max)();
constexpr std::uint8_t telemetry_bit = 1, truck_bit = 2, route_bit = 4, lights_bit = 8;
constexpr std::uint8_t all = telemetry_bit | truck_bit | route_bit | lights_bit;
static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(float) == 4 && sizeof(double) == 8);

class Writer {
public:
    template<typename T>
    void number(T value)
    {
        const auto bytes = reinterpret_cast<const std::uint8_t*>(&value);
        append(bytes, sizeof(value));
    }

    void text(const std::string& value, bool nullable)
    {
        if (value.size() > unavailable || (nullable && value.size() == unavailable))
            throw std::length_error("Game message text exceeds its UTF-8 byte limit");
        if (!value.empty() && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                value.data(), static_cast<int>(value.size()), nullptr, 0) == 0)
            throw std::runtime_error("Game message text is not valid UTF-8");
        number(static_cast<std::uint16_t>(value.size()));
        append(reinterpret_cast<const std::uint8_t*>(value.data()), value.size());
    }

    template<typename T, typename WriteItem>
    void list(const std::optional<std::vector<T>>& items, WriteItem write_item)
    {
        if (!items) {
            number(unavailable);
            return;
        }
        if (items->size() >= unavailable)
            throw std::length_error("Game message list exceeds its item limit");
        number(static_cast<std::uint16_t>(items->size()));
        for (const auto& item : *items)
            write_item(item);
    }

    void telemetry(const Telemetry& sample)
    {
        number(static_cast<std::uint8_t>(sample.status));
        if (sample.status == TelemetryStatus::sampled) {
            number(sample.time);
            number(sample.x);
            number(sample.y);
            number(sample.z);
            number(sample.heading);
            number(sample.speed);
        }
    }

    std::vector<std::uint8_t> bytes;

private:
    void append(const std::uint8_t* data, std::size_t count)
    {
        if (count > GamePipeSender::max_message_size - 2 - bytes.size())
            throw std::length_error("Game pipe message exceeds 128 KiB");
        bytes.insert(bytes.end(), data, data + count);
    }
};

}

std::uint8_t state_changes(const NavigationState& previous, const NavigationState& next)
{
    std::uint8_t mask = 0;
    if (previous.telemetry != next.telemetry) mask |= telemetry_bit;
    if (previous.truck != next.truck) mask |= truck_bit;
    if (previous.route != next.route) mask |= route_bit;
    if (previous.lights != next.lights) mask |= lights_bit;
    return mask;
}

std::vector<std::uint8_t> encode_state(const NavigationState& state, std::optional<std::uint8_t> mask)
{
    Writer writer;
    if (mask) writer.number(*mask);
    const auto fields = mask.value_or(all);
    if (fields & telemetry_bit) writer.telemetry(state.telemetry);
    if (fields & truck_bit) {
        if (state.truck) writer.text(*state.truck, true);
        else writer.number(unavailable);
    }
    if (fields & route_bit) writer.list(state.route, [&](const RouteNode& node) {
        writer.number(node.uid);
        writer.number(node.distance);
        writer.number(node.time);
    });
    if (fields & lights_bit) writer.list(state.lights, [&](const Light& light) {
        writer.number(static_cast<std::uint8_t>(light.identity.has_value()));
        if (light.identity) {
            writer.number(light.identity->prefab_uid);
            writer.number(light.identity->id);
        }
        writer.number(light.x);
        writer.number(light.y);
        writer.number(light.z);
        writer.number(light.qx);
        writer.number(light.qy);
        writer.number(light.qz);
        writer.number(light.qw);
        writer.number(light.state);
        writer.number(light.time);
    });
    return std::move(writer.bytes);
}

std::vector<std::uint8_t> encode_fine(std::uint64_t time, std::int64_t amount,
    const std::string& offence, const Telemetry& telemetry)
{
    Writer writer;
    writer.number(time);
    writer.number(amount);
    writer.text(offence, false);
    writer.telemetry(telemetry);
    return std::move(writer.bytes);
}

}
