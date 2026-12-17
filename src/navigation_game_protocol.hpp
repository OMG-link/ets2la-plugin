#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace link_ets2_nav {

enum class TelemetryStatus : std::uint8_t { paused, waiting, sampled };

struct Telemetry {
    TelemetryStatus status = TelemetryStatus::paused;
    std::uint64_t time = 0;
    double x = 0, y = 0, z = 0;
    float heading = 0, speed = 0;
    bool operator==(const Telemetry&) const = default;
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
    bool operator==(const Light&) const = default;
};

using Route = std::optional<std::vector<RouteNode>>;
using Lights = std::optional<std::vector<Light>>;

struct NavigationState {
    Telemetry telemetry;
    std::optional<std::string> truck;
    Route route;
    Lights lights;
};

inline constexpr std::uint8_t full_state_type = 0x10;
inline constexpr std::uint8_t state_update_type = 0x11;
inline constexpr std::uint8_t fine_type = 0x20;

std::uint8_t state_changes(const NavigationState& previous, const NavigationState& next);
std::vector<std::uint8_t> encode_state(const NavigationState& state, std::optional<std::uint8_t> mask = {});
std::vector<std::uint8_t> encode_fine(std::uint64_t time, std::int64_t amount,
    const std::string& offence, const Telemetry& telemetry);

}
