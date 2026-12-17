#pragma once

#include <cstdint>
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

struct Placement {
    double x, y, z;
    float heading;
    bool operator==(const Placement&) const = default;
};

struct Telemetry {
    std::uint64_t time = 0;
    bool paused = true;
    Reported<std::optional<Placement>> placement;
    Reported<std::optional<float>> speed;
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

struct NavigationState {
    Telemetry telemetry;
    Reported<std::optional<std::string>> truck;
    StateList<RouteNode> route;
    StateList<Light> lights;
};

inline constexpr std::uint8_t full_state_type = 0x10;
inline constexpr std::uint8_t state_update_type = 0x11;
inline constexpr std::uint8_t fine_type = 0x20;

void require_full_state_fits(const NavigationState& state);
std::vector<std::uint8_t> encode_full_state(const NavigationState& state);
std::vector<std::uint8_t> encode_update(const NavigationState& previous, const NavigationState& state);
std::vector<std::uint8_t> encode_fine(std::uint64_t time, std::int64_t amount,
    const std::string& offence, const Telemetry& telemetry);

}