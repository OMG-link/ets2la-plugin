#include "navigation_game_fields.hpp"

#include <Windows.h>
#include <bit>
#include <stdexcept>

namespace link_ets2_nav::fields {
namespace {

static_assert(std::endian::native == std::endian::little);

constexpr Channel sdk_channels[] = {
#define LIMIT(...)
#define CHANNEL(id, scope, name, type, indices) {id, ChannelScope::scope, name, Type::type, indices},
#define ATTRIBUTE(...)
#define EVENT_FIELD(...)
#include "navigation_game_fields.inc"
#undef CHANNEL
};

constexpr Attribute sdk_attributes[] = {
#define CHANNEL(...)
#undef ATTRIBUTE
#define ATTRIBUTE(id, scope, name, type, indices) {id, scope, name, Type::type, indices},
#include "navigation_game_fields.inc"
#undef ATTRIBUTE
};

constexpr EventField sdk_events[] = {
#define ATTRIBUTE(...)
#undef EVENT_FIELD
#define EVENT_FIELD(id, event, name, type) {id, event, name, Type::type},
#include "navigation_game_fields.inc"
#undef LIMIT
#undef CHANNEL
#undef ATTRIBUTE
#undef EVENT_FIELD
};

static_assert(std::size(sdk_channels) == 106 && std::size(sdk_attributes) == 60);

template<class T>
void append(Bytes& bytes, T value)
{
    const auto start = reinterpret_cast<const std::uint8_t*>(&value);
    bytes.insert(bytes.end(), start, start + sizeof(value));
}

template<class T>
void vector(Bytes& bytes, const T& value)
{
    append(bytes, value.x);
    append(bytes, value.y);
    append(bytes, value.z);
}

template<class T>
void placement(Bytes& bytes, const T& value)
{
    vector(bytes, value.position);
    append(bytes, value.orientation.heading);
    append(bytes, value.orientation.pitch);
    append(bytes, value.orientation.roll);
}

}

std::span<const Channel> channels() { return sdk_channels; }
std::span<const Attribute> attributes() { return sdk_attributes; }
std::span<const EventField> event_fields() { return sdk_events; }

const Channel& channel(std::uint16_t id)
{
    const auto index = id <= 4 ? id - 3 : id - 5;
    if (index < 0 || static_cast<std::size_t>(index) >= std::size(sdk_channels) || sdk_channels[index].id != id)
        throw std::logic_error("Unknown telemetry field in game state");
    return sdk_channels[index];
}

const Attribute& attribute(std::uint8_t id)
{
    if (id == 0 || id > std::size(sdk_attributes))
        throw std::logic_error("Unknown configuration attribute in game state");
    return sdk_attributes[id - 1];
}

scs_value_type_t sdk_type(Type type) { return static_cast<scs_value_type_t>(type); }

void validate_text(std::string_view text)
{
    if (text.size() > 0xffff)
        throw std::length_error("Game message text exceeds its UTF-8 byte limit");
    if (!text.empty() && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
            text.data(), static_cast<int>(text.size()), nullptr, 0) == 0)
        throw std::runtime_error("Game message text is not valid UTF-8");
}

Bytes copy_value(Type type, const scs_value_t& value)
{
    if (value.type != sdk_type(type))
        throw std::runtime_error("Unexpected SCS telemetry value type");

    Bytes bytes;
    switch (type) {
    case Type::Bool: append(bytes, static_cast<std::uint8_t>(value.value_bool.value != 0)); break;
    case Type::U32: append(bytes, value.value_u32.value); break;
    case Type::S32: append(bytes, value.value_s32.value); break;
    case Type::U64: append(bytes, value.value_u64.value); break;
    case Type::S64: append(bytes, value.value_s64.value); break;
    case Type::Float: append(bytes, value.value_float.value); break;
    case Type::FVector: vector(bytes, value.value_fvector); break;
    case Type::FPlacement: placement(bytes, value.value_fplacement); break;
    case Type::DPlacement: placement(bytes, value.value_dplacement); break;
    case Type::Text: {
        if (!value.value_string.value)
            throw std::runtime_error("SCS telemetry supplied a null text value");
        const std::string_view text(value.value_string.value);
        const bool fits = text.size() <= 0xffff;
        if (fits) validate_text(text);
        // Preserve oversized reports until the source changes; size validation blocks wire use.
        append(bytes, static_cast<std::uint16_t>(fits ? text.size() : 0));
        bytes.insert(bytes.end(), text.begin(), text.end());
        break;
    }
    }
    return bytes;
}

}
