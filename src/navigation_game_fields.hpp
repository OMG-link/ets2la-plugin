#pragma once

#include <scssdk_value.h>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace link_ets2_nav::fields {

enum class Type : scs_value_type_t {
    Bool = SCS_VALUE_TYPE_bool, U32 = SCS_VALUE_TYPE_u32, S32 = SCS_VALUE_TYPE_s32,
    U64 = SCS_VALUE_TYPE_u64, S64 = SCS_VALUE_TYPE_s64, Float = SCS_VALUE_TYPE_float,
    FVector = SCS_VALUE_TYPE_fvector, FPlacement = SCS_VALUE_TYPE_fplacement,
    DPlacement = SCS_VALUE_TYPE_dplacement, Text = SCS_VALUE_TYPE_string
};

enum class ChannelScope { General, Truck, Trailer, Job };
enum ConfigScope : std::uint8_t { Truck = 1, Trailer = 2, Vehicle = Truck | Trailer, Controls = 4, Shifter = 8, Job = 16 };

inline constexpr std::uint32_t SdkIndex = SCS_U32_NIL;
inline constexpr std::uint32_t ConfiguredWheels = SdkIndex - 1; // Range comes from wheels.count.
#define LIMIT(name, count) inline constexpr std::uint8_t name = count;
#define CHANNEL(...)
#define ATTRIBUTE(...)
#define EVENT_FIELD(...)
#include "navigation_game_fields.inc"
#undef LIMIT
#undef CHANNEL
#undef ATTRIBUTE
#undef EVENT_FIELD

struct Channel {
    std::uint16_t id;
    ChannelScope scope;
    std::string_view name;
    Type type;
    std::uint32_t index_count;
};

struct Attribute {
    std::uint8_t id;
    std::uint8_t scope;
    std::string_view name;
    Type type;
    std::uint32_t index_count;
};

struct EventField {
    std::uint8_t type;
    std::string_view event, name;
    Type value_type;
};

using Bytes = std::vector<std::uint8_t>;

std::span<const Channel> channels();
std::span<const Attribute> attributes();
std::span<const EventField> event_fields();
const Channel& channel(std::uint16_t id);
const Attribute& attribute(std::uint8_t id);
scs_value_type_t sdk_type(Type type);
Bytes copy_value(Type type, const scs_value_t& value);
void validate_text(std::string_view text);

}
