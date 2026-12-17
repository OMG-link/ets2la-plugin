#pragma once

#include "navigation_game_fields.hpp"

#include <array>
#include <compare>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace link_ets2_nav {

template<class T>
struct Reported {
    bool known = false;
    T value{};
    bool operator==(const Reported&) const = default;
};

struct ChannelKey {
    std::uint16_t id;
    std::uint8_t trailer = 0;
    std::uint32_t index = fields::SdkIndex;
    auto operator<=>(const ChannelKey&) const = default;
};

using ChannelValues = std::map<ChannelKey, std::optional<fields::Bytes>>;

struct Telemetry {
    std::uint64_t time = 0;
    std::uint64_t paused_time = 0, render_time = 0;
    bool paused = true;
    std::shared_ptr<const ChannelValues> channels;
};

struct RouteNode {
    std::uint64_t uid;
    float distance, time;
    bool operator==(const RouteNode&) const = default;
};

struct LightId {
    std::uint64_t prefab_uid;
    std::uint32_t id;
    bool operator==(const LightId&) const = default;
};

struct Light {
    std::optional<LightId> identity;
    float x, y, z, qx, qy, qz, qw;
    std::uint32_t state;
    float time;
};

using Route = std::optional<std::vector<RouteNode>>;
using Lights = std::optional<std::vector<Light>>;

template<class T>
using StateList = Reported<std::shared_ptr<const std::vector<T>>>;

struct AttributeKey {
    std::uint8_t id;
    std::uint32_t index = fields::SdkIndex;
    auto operator<=>(const AttributeKey&) const = default;
};

using Attributes = std::map<AttributeKey, fields::Bytes>;
using Configuration = Reported<std::shared_ptr<const Attributes>>;
// The vehicle group carries a u8 count, then these u8 slots and their configuration tables.
inline constexpr std::uint8_t truck_config = 0, first_trailer_config = 1;
inline constexpr std::uint8_t controls_config = first_trailer_config + fields::Trailers;
inline constexpr std::uint8_t shifter_config = controls_config + 1;
using VehicleConfigurations = std::array<Configuration, shifter_config + 1>;

struct GameInfo {
    std::string id, version, executable, installation, user_directory, plugin_version;
    std::uint32_t sdk_version = 0, game_telemetry_version = 0;
};

struct NavigationState {
    Telemetry telemetry;
    VehicleConfigurations vehicles;
    StateList<RouteNode> route;
    StateList<Light> lights;
    std::shared_ptr<const GameInfo> game;
    Configuration job;
};

inline constexpr std::uint8_t full_state_type = 0x10;
inline constexpr std::uint8_t state_update_type = 0x11;

void require_full_state_fits(const NavigationState& state);
std::vector<std::uint8_t> encode_full_state(const NavigationState& state);
std::vector<std::uint8_t> encode_update(const NavigationState& previous, const NavigationState& state);
std::vector<std::uint8_t> encode_event(std::uint64_t time,
    std::span<const fields::Bytes> attributes, const Telemetry& telemetry);

}
