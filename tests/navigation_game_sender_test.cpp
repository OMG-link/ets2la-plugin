#include "navigation_game_session.hpp"
#include "navigation_game_probe_metrics.hpp"
#include "navigation_game_sources.hpp"
#include "memory/memory_utils.hpp"
#include "patterns.hpp"
#include "prism/management/item/node_item.hpp"
#include "prism/management/item/prefab_item.hpp"
#include "prism/management/item/segment.hpp"
#include "prism/management/item/semaphore_instance.hpp"
#include "prism/navigation/route_task.hpp"
#include "prism/traffic/objects/traffic_light.hpp"
#include "prism/traffic/objects/traffic_semaphore_actor.hpp"

#include <common/scssdk_telemetry_common_configs.h>
#include <common/scssdk_telemetry_common_gameplay_events.h>
#include <common/scssdk_telemetry_truck_common_channels.h>
#include <algorithm>
#include <array>
#include <deque>
#include <iostream>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>

namespace ets2la_plugin::memory {
// Provide the SDK route and traffic patterns but leave the nearby prefab pattern missing.
uint64_t get_address_for_pattern(const char* pattern, uint64_t)
{
    const std::string_view requested(pattern);
    static const uint32_t offset = 4;
    const auto address = reinterpret_cast<uint64_t>(&offset);
    if (requested == patterns::base_ctrl::pattern)
        return address - patterns::base_ctrl::offset_game_actor;
    if (requested == patterns::game_ctrl::gps_manager::pattern || requested == patterns::game_traffic::pattern)
        return address;
    if (requested == patterns::base_ctrl::nearby_kdop_items::pattern)
        return 0;
    throw std::invalid_argument("Unexpected navigation pattern");
}

uint64_t get_absolute_address_from_offset(uint64_t, uint64_t)
{
    static const std::uintptr_t game_object = 0;
    return reinterpret_cast<uint64_t>(&game_object);
}
}

namespace ets2la_plugin::prism {
// The game normally supplies these vtables. The fixture owns the same object layouts.
template<class T> void array_t<T>::destructor() {}
void thread::task_t::destructor() {}
void kdop_item_t::destructor() {}
void driveable_item_t::destructor() {}
void segment_t::destructor() {}
void traffic_object_t::destructor() {}
ETrafficObjectType traffic_object_t::get_type() const { return traffic_ai_vehicle; }
void traffic_model_t::destructor() {}
void traffic_obstacle_t::destructor() {}
void traffic_physics_object_t::destructor() {}
void sound_player_semaphore_t::destructor() {}
void traffic_item_rule_source_t::destructor() {}
}

namespace {
using link_ets2_nav::NavigationGameSession;
namespace prism = ets2la_plugin::prism;
namespace fields = link_ets2_nav::fields;

struct Sdk {
    using ChannelKey = std::pair<std::string, scs_u32_t>;
    struct ChannelRegistration {
        scs_telemetry_channel_callback_t callback;
        scs_context_t context;
        fields::Type type;
        link_ets2_nav::Reported<std::optional<fields::Bytes>> last;
    };
    inline static std::map<scs_event_t, std::pair<scs_telemetry_event_callback_t, scs_context_t>> events;
    inline static std::map<ChannelKey, ChannelRegistration> channels;
    inline static std::vector<std::string> logs;
    inline static bool fail_registration = false;
    inline static bool paused = true;

    static SCSAPI_VOID log(scs_log_type_t, scs_string_t reason) { logs.emplace_back(reason); }

    static SCSAPI_RESULT register_event(scs_event_t event, scs_telemetry_event_callback_t callback,
        scs_context_t context)
    {
        return events.emplace(event, std::make_pair(callback, context)).second
            ? SCS_RESULT_ok : SCS_RESULT_generic_error;
    }

    static SCSAPI_RESULT unregister_event(scs_event_t event)
    {
        events.erase(event);
        return SCS_RESULT_ok;
    }

    static SCSAPI_RESULT register_channel(scs_string_t name, scs_u32_t index, scs_value_type_t type, scs_u32_t flags,
        scs_telemetry_channel_callback_t callback, scs_context_t context)
    {
        if (flags != SCS_TELEMETRY_CHANNEL_FLAG_no_value ||
            (fail_registration && !channels.empty()))
            return SCS_RESULT_generic_error;
        return channels.emplace(ChannelKey{name, index},
            ChannelRegistration{callback, context, static_cast<fields::Type>(type), {}}).second
            ? SCS_RESULT_ok : SCS_RESULT_generic_error;
    }

    static SCSAPI_RESULT unregister_channel(scs_string_t name, scs_u32_t index, scs_value_type_t type)
    {
        const ChannelKey key{name, index};
        if (fields::sdk_type(channels.at(key).type) != type)
            return SCS_RESULT_generic_error;
        channels.erase(key);
        return SCS_RESULT_ok;
    }

    static void event(scs_event_t event, const void* info = nullptr)
    {
        if (event == SCS_TELEMETRY_EVENT_paused || event == SCS_TELEMETRY_EVENT_started)
            paused = event == SCS_TELEMETRY_EVENT_paused;
        const auto [callback, context] = events.at(event);
        callback(event, info, context);
    }

    static void channel(scs_string_t name, const scs_value_t* value, scs_u32_t index = SCS_U32_NIL)
    {
        auto& entry = channels.at({name, index});
        auto report = link_ets2_nav::Reported<std::optional<fields::Bytes>>{
            true, value ? std::optional{fields::copy_value(entry.type, *value)} : std::nullopt};
        if (report == entry.last) return;
        entry.last = std::move(report);
        entry.callback("same-debug-name-for-every-channel", 777, value, entry.context);
    }
};

struct Rule : prism::traffic_light_t {
    prism::ETrafficObjectType type = prism::traffic_light;
    prism::ETrafficObjectType get_type() const override { return type; }
};

struct Actor : prism::traffic_semaphore_actor_t {
    prism::ETrafficObjectType get_type() const override { return prism::traffic_semaphore_actor; }
};

struct Sources {
    void route_from(const std::vector<link_ets2_nav::RouteNode>& data)
    {
        nodes.resize(data.size());
        items.resize(data.size());
        for (std::size_t i = 0; i < data.size(); ++i) {
            nodes[i].uid = data[i].uid;
            items[i].node = &nodes[i];
            items[i].total_distance_till_end = data[i].distance;
            items[i].total_time_till_end = data[i].time;
        }
        task.physical_route_items.value = items.data();
        task.physical_route_items.size = items.size();
        route_available = true;
        route_active = true;
    }

    void lights_from(std::size_t count, std::uint32_t state, bool all_owned = false)
    {
        rules = std::vector<Rule>(count + 1);
        actors = std::vector<Actor>(count + 1);
        instances.clear();
        traffic_objects.clear();
        for (std::size_t i = 0; i < actors.size(); ++i) {
            auto& rule = rules[i];
            auto& actor = actors[i];
            rule.type = i == count ? prism::traffic_gate : prism::traffic_light;
            rule.state = state;
            rule.state_time_remaining = 12.5f;
            actor.traffic_rule = &rule;
            actor.placement = {{static_cast<float>(i), 5, 7}, 2, -3, {1, 0.25f, 0.5f, 0.75f}};
            traffic_objects.push_back(&actor);
            if (all_owned || i == 0 || i == 1 || i == count)
                instances.push_back({0xf0000007, 0, &actor});
        }
        segment.semaphore_instances.value = instances.data();
        segment.semaphore_instances.size = instances.size();
        static_cast<prism::kdop_item_t&>(prefab).item_type = 4;
        prefab.uid = 0xF000000000000001;
        prefab.segment = &segment;
        nearby.value = prefab_item.data();
        nearby.size = prefab_item.size();
        objects.value = traffic_objects.data();
        objects.size = traffic_objects.size();
        lights_available = true;
    }

    link_ets2_nav::Route route() const
    {
        return route_available ? link_ets2_nav::collect_route(route_active ? &task : nullptr) : std::nullopt;
    }

    link_ets2_nav::Lights lights() const
    {
        return link_ets2_nav::collect_lights(lights_available ? &nearby : nullptr, &objects);
    }

    bool route_available = false;
    bool route_active = false;
    bool lights_available = false;
    bool throw_on_read = false;
    prism::route_task_t task{};
    std::vector<prism::node_item_t> nodes;
    std::vector<prism::physical_route_item_t> items;
    prism::segment_t segment{};
    prism::prefab_item_t prefab{};
    std::array<prism::kdop_item_t*, 1> prefab_item{&prefab};
    prism::array_dyn_t<prism::kdop_item_t*> nearby{};
    prism::array_dyn_t<prism::traffic_object_t*> objects{};
    std::vector<prism::semaphore_instance_t> instances;
    std::vector<prism::traffic_object_t*> traffic_objects;
    std::vector<Rule> rules;
    std::vector<Actor> actors;
};

scs_value_t sample_value(fields::Type type, int seed, std::deque<std::string>& strings, std::string_view name = {})
{
    scs_value_t value{};
    value.type = fields::sdk_type(type);
    const auto f = static_cast<float>(seed);
    const auto d = static_cast<double>(seed);
    switch (type) {
    case fields::Type::Bool: value.value_bool.value = seed % 2 != 0; break;
    case fields::Type::U32: value.value_u32.value = seed; break;
    case fields::Type::S32: value.value_s32.value = -seed; break;
    case fields::Type::U64: value.value_u64.value = 6000000000ULL + seed; break;
    case fields::Type::S64: value.value_s64.value = -5000000000LL - seed; break;
    case fields::Type::Float: value.value_float.value = seed == 0 ? 0 : f + 0.25f; break;
    case fields::Type::FVector: value.value_fvector = {f + 0.25f, -f - 0.5f, f + 0.75f}; break;
    case fields::Type::FPlacement:
        value.value_fplacement.position = {f + 0.25f, -f - 0.5f, f + 0.75f};
        value.value_fplacement.orientation = {0.25f, -0.125f, 0.375f};
        break;
    case fields::Type::DPlacement:
        value.value_dplacement.position = {d + 0.25, -d - 0.5, d + 0.75};
        value.value_dplacement.orientation = {0.25f, -0.125f, 0.375f};
        break;
    case fields::Type::Text:
        strings.push_back(std::string(name) + "-" + std::to_string(seed));
        value.value_string.value = strings.back().c_str();
        break;
    }
    return value;
}

void configuration(const std::string& id, const std::string& mode, int seed, unsigned wheels)
{
    if (mode == "unavailable") {
        const scs_telemetry_configuration_t event{id.c_str(), nullptr};
        Sdk::event(SCS_TELEMETRY_EVENT_configuration, &event);
        return;
    }
    const auto scope = id == "truck" ? fields::Truck : id == "controls" ? fields::Controls :
        id == "hshifter" ? fields::Shifter : id == "job" ? fields::Job : fields::Trailer;
    std::vector<scs_named_value_t> attributes;
    std::deque<std::string> strings;
    if (mode == "complete") {
        if (scope == fields::Shifter) {
            scs_value_t alias{};
            alias.type = SCS_VALUE_TYPE_u32;
            alias.value_u32.value = 1;
            attributes.push_back({"selector.count", 0, 0, alias});
        }
        const auto definitions = fields::attributes();
        for (auto item = definitions.rbegin(); item != definitions.rend(); ++item) {
            if ((item->scope & scope) == 0) continue;
            const auto count = item->index_count == 0 ? 1 :
                item->index_count == fields::ConfiguredWheels ? wheels : 2;
            for (std::uint32_t i = count; i != 0; --i) {
                auto value = sample_value(item->type, seed + item->id + i - 1, strings, item->name);
                if (item->name == "wheels.count") value.value_u32.value = wheels;
                if (item->name == "selector.count") value.value_u32.value = 2;
                attributes.push_back({item->name.data(), item->index_count == 0 ? SCS_U32_NIL : i - 1, 0, value});
            }
        }
    } else if (mode != "empty") {
        throw std::invalid_argument("Unknown configuration probe mode");
    }
    attributes.emplace_back();
    const scs_telemetry_configuration_t event{id.c_str(), attributes.data()};
    Sdk::event(SCS_TELEMETRY_EVENT_configuration, &event);
    for (auto& text : strings) text.assign(text.size(), '#');
    attributes.assign(1, {});
}

void gameplay(std::uint8_t type, int seed)
{
    std::deque<std::string> strings;
    std::vector<scs_named_value_t> values;
    const auto definitions = fields::event_fields();
    std::string_view name;
    for (auto item = definitions.begin(); item != definitions.end(); ++item) {
        if (item->type != type) continue;
        name = item->event;
        auto value = sample_value(item->value_type, seed + static_cast<int>(values.size()), strings, item->name);
        values.push_back({item->name.data(), SCS_U32_NIL, 0, value});
    }
    if (name.empty()) throw std::invalid_argument("Unknown gameplay probe event");
    std::reverse(values.begin(), values.end());
    values.emplace_back();
    const scs_telemetry_gameplay_event_t event{name.data(), values.data()};
    Sdk::event(SCS_TELEMETRY_EVENT_gameplay, &event);
    for (auto& text : strings) text.assign(text.size(), '#');
    values.assign(1, {});
}

std::vector<std::uint8_t> queued_events;
std::vector<std::pair<Sdk::ChannelKey, std::optional<int>>> queued_channels;

void truck(std::string name)
{
    if (name == "unicode")
        name = "\xe8\xbd\xa6";
    scs_named_value_t attributes[2]{};
    if (name != "absent") {
        attributes[0].name = name == "missing" ? "ignored" : SCS_TELEMETRY_CONFIG_ATTRIBUTE_name;
        attributes[0].index = SCS_U32_NIL;
        attributes[0].value.type = SCS_VALUE_TYPE_string;
        attributes[0].value.value_string.value = name.data();
    }
    const scs_telemetry_configuration_t configuration{SCS_TELEMETRY_CONFIG_truck,
        name == "missing" ? nullptr : attributes};
    Sdk::event(SCS_TELEMETRY_EVENT_configuration, &configuration);
    name.assign(name.size(), '#');
}

void fine(bool malformed)
{
    std::string offence = "speeding";
    scs_named_value_t attributes[3]{};
    attributes[0].name = SCS_TELEMETRY_GAMEPLAY_EVENT_ATTRIBUTE_fine_offence;
    attributes[0].value.type = SCS_VALUE_TYPE_string;
    attributes[0].value.value_string.value = offence.data();
    if (!malformed) {
        attributes[1].name = SCS_TELEMETRY_GAMEPLAY_EVENT_ATTRIBUTE_fine_amount;
        attributes[1].value.type = SCS_VALUE_TYPE_s64;
        attributes[1].value.value_s64.value = -5000000000LL;
    }
    const scs_telemetry_gameplay_event_t gameplay{SCS_TELEMETRY_GAMEPLAY_EVENT_player_fined, attributes};
    Sdk::event(SCS_TELEMETRY_EVENT_gameplay, &gameplay);
    offence.assign(offence.size(), '#');
}

void frame(std::uint64_t time, const std::string& speed, bool speed_first, int fines = 0,
    const std::string& position = "100.25", std::uint64_t paused_time = 0, std::uint64_t render_time = 0)
{
    scs_telemetry_frame_start_t start{};
    start.simulation_time = time;
    start.paused_simulation_time = paused_time;
    start.render_time = render_time;
    Sdk::event(SCS_TELEMETRY_EVENT_frame_start, &start);
    for (int i = 0; i < fines; ++i)
        fine(fines == 3);
    for (auto type : queued_events)
        gameplay(type, 15);
    queued_events.clear();

    scs_value_t placement{};
    placement.type = SCS_VALUE_TYPE_dplacement;
    if (position != "skip" && position != "missing")
        placement.value_dplacement.position = {std::stod(position), -12.5, 7.125};
    placement.value_dplacement.orientation.heading = 0.25f;
    scs_value_t velocity{};
    velocity.type = SCS_VALUE_TYPE_float;
    if (speed != "missing" && speed != "skip")
        velocity.value_float.value = std::stof(speed);
    const auto send_speed = [&] {
        if (speed != "skip")
            Sdk::channel(SCS_TELEMETRY_TRUCK_CHANNEL_speed, speed == "missing" ? nullptr : &velocity);
        velocity = {};
    };
    if (!Sdk::paused) {
        for (const auto& [key, seed] : queued_channels) {
            std::deque<std::string> strings;
            const auto value = seed ? sample_value(Sdk::channels.at(key).type, *seed, strings) : scs_value_t{};
            Sdk::channel(key.first.c_str(), seed ? &value : nullptr, key.second);
        }
        if (speed_first) send_speed();
        if (position != "skip")
            Sdk::channel(SCS_TELEMETRY_TRUCK_CHANNEL_world_placement, position == "missing" ? nullptr : &placement);
        placement = {};
        if (!speed_first) send_speed();
    }
    queued_channels.clear();
    Sdk::event(SCS_TELEMETRY_EVENT_frame_end);
}

int serve(const std::wstring& name, bool missing_nearby_prefabs, bool with_game_info)
{
    scs_telemetry_init_params_v101_t sdk{};
    sdk.common.log = Sdk::log;
    sdk.register_for_event = Sdk::register_event;
    sdk.unregister_from_event = Sdk::unregister_event;
    sdk.register_for_channel = Sdk::register_channel;
    sdk.unregister_from_channel = Sdk::unregister_channel;
    Sources sources;
    const auto route = [&] {
        if (sources.throw_on_read) throw std::runtime_error("Simulated game source failure");
        return sources.route();
    };
    const auto lights = [&] { return sources.lights(); };
    std::unique_ptr<NavigationGameSession> session;
    bool started;
    if (missing_nearby_prefabs) {
        session = link_ets2_nav::start_navigation_game(sdk, route, lights, name.c_str());
        started = session != nullptr;
    } else {
        const auto game = with_game_info ? std::make_shared<const link_ets2_nav::GameInfo>(link_ets2_nav::GameInfo{
            "eut2", "1.62.4.3", "C:/\xe6\xb8\xb8\xe6\x88\x8f/bin/win_x64/eurotrucks2.exe",
            "C:/\xe6\xb8\xb8\xe6\x88\x8f", "D:/\xe5\xad\x98\xe6\xa1\xa3/Euro Truck Simulator 2",
            "1.62.0", SCS_TELEMETRY_VERSION_1_01, 0x00010012}) : nullptr;
        session = std::make_unique<NavigationGameSession>(sdk, route, lights, name.c_str(), game);
        started = session->start();
    }
    if (started == Sdk::fail_registration)
        throw std::runtime_error("Unexpected SDK initialization result");
    if (!started) {
        session.reset();
        if (!Sdk::events.empty() || !Sdk::channels.empty())
            throw std::runtime_error("SDK callbacks were left registered after failed startup");
    }
    std::cout << "ready" << std::endl;
    for (std::string line; std::getline(std::cin, line);) {
        if (line.compare(0, 3, "\xef\xbb\xbf") == 0)
            line.erase(0, 3);
        std::istringstream input(line);
        std::string command;
        input >> command;
        if (command == "stop") return 0;
        if (command == "logs") {
            for (const auto& log : Sdk::logs) std::cout << "log " << log << '\n';
            Sdk::logs.clear();
        } else if (command == "profile") {
            const auto& stats = link_ets2_nav::probe_metrics;
            std::cout << "profile " << stats.event_callbacks << ' ' << stats.channel_callbacks << ' '
                << stats.full_encodes << ' ' << stats.update_encodes << ' ' << stats.sent_bytes << ' '
                << stats.collect_ns << ' ' << stats.encode_ns << '\n';
        } else if (command == "reset-profile") {
            link_ets2_nav::probe_metrics = {};
        } else if (command == "check-closed") {
            if (WaitNamedPipeW(name.c_str(), 1) || GetLastError() != ERROR_FILE_NOT_FOUND)
                throw std::runtime_error("The game pipe is still present");
        } else if (command == "truck") {
            std::string value;
            input >> value;
            truck(value);
        } else if (command == "config") {
            std::string id, mode;
            int seed = 1;
            unsigned wheels = fields::Wheels;
            if (!(input >> id >> mode)) throw std::invalid_argument("Missing configuration ID or mode");
            if (input >> seed) input >> wheels;
            configuration(id, mode, seed, wheels);
        } else if (command == "event") {
            unsigned type;
            if (!(input >> type) || type > 255) throw std::invalid_argument("Invalid gameplay event type");
            queued_events.push_back(static_cast<std::uint8_t>(type));
        } else if (command == "channel") {
            std::string name, index, value;
            if (!(input >> name >> index >> value)) throw std::invalid_argument("Invalid channel report");
            queued_channels.push_back({{name, index == "-" ? SCS_U32_NIL : static_cast<scs_u32_t>(std::stoul(index))},
                value == "missing" ? std::nullopt : std::optional{std::stoi(value)}});
        } else if (command == "sample-all") {
            int ordinal = 0;
            for (const auto& [key, entry] : Sdk::channels)
                queued_channels.push_back({key, ++ordinal});
        } else if (command == "registrations") {
            for (const auto& [key, entry] : Sdk::channels)
                std::cout << key.first << ' ' << key.second << ' ' << fields::sdk_type(entry.type) << '\n';
        } else if (command == "start" || command == "pause") {
            Sdk::event(command == "start" ? SCS_TELEMETRY_EVENT_started : SCS_TELEMETRY_EVENT_paused);
        } else if (command == "route") {
            std::string kind;
            input >> kind;
            if (kind == "unavailable" || kind == "empty") {
                sources.route_available = kind == "empty";
                sources.route_active = false;
            } else if (kind == "trim") {
                std::size_t count;
                if (!(input >> count) || count >= sources.items.size())
                    throw std::invalid_argument("Invalid route trim size");
                sources.items.erase(sources.items.begin(), sources.items.begin() + count);
                sources.task.physical_route_items.value = sources.items.data();
                sources.task.physical_route_items.size = sources.items.size();
            } else {
                std::vector<link_ets2_nav::RouteNode> data;
                if (kind == "size") {
                    std::size_t size;
                    if (!(input >> size)) throw std::invalid_argument("Missing route size");
                    for (std::size_t i = 0; i < size; ++i)
                        data.push_back({0xf000000000000000 + i, static_cast<float>(i), static_cast<float>(i)});
                } else if (kind == "nodes") {
                    for (link_ets2_nav::RouteNode node; input >> node.uid >> node.distance >> node.time;)
                        data.push_back(node);
                } else throw std::invalid_argument("Unknown route source");
                sources.route_from(data);
            }
        } else if (command == "lights" || command == "lights-owned") {
            std::size_t count;
            std::uint32_t state;
            if (!(input >> count >> state)) throw std::invalid_argument("Missing light count or state");
            sources.lights_from(count, state, command == "lights-owned");
        } else if (command == "lights-unavailable") {
            sources.lights_available = false;
        } else if (command == "light-value") {
            std::size_t index;
            std::uint32_t state;
            float time;
            if (!(input >> index >> state >> time)) throw std::invalid_argument("Invalid light value");
            sources.rules.at(index).state = state;
            sources.rules.at(index).state_time_remaining = time;
        } else if (command == "swap-prefab-lights") {
            std::swap(sources.instances.at(0), sources.instances.at(1));
        } else if (command == "frame") {
            std::uint64_t time;
            std::string speed, order;
            int fines;
            if (!(input >> time >> speed >> order >> fines)) throw std::invalid_argument("Invalid frame");
            std::string position = "100.25";
            std::uint64_t paused_time = 0, render_time = 0;
            if (input >> position) input >> paused_time >> render_time;
            frame(time, speed, order == "speed-first", fines, position, paused_time, render_time);
        } else if (command == "fill") {
            for (std::uint64_t tick = 900; tick < 908; ++tick) {
                sources.items[0].total_time_till_end = static_cast<float>(tick);
                frame(tick, "8", true);
            }
        } else if (command == "throw") {
            sources.throw_on_read = true;
            frame(500, "8", false);
        } else throw std::invalid_argument("Unknown navigation probe command");
        std::cout << "ok" << std::endl;
    }
    return 0;
}
}

int wmain(int argc, wchar_t** argv)
{
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    try {
        if (argc < 2 || argc > 3) throw std::invalid_argument("Expected a pipe name and optional mode");
        const auto mode = argc == 3 ? std::wstring_view(argv[2]) : std::wstring_view{};
        Sdk::fail_registration = mode == L"registration-failure";
        return serve(LR"(\\.\pipe\)" + std::wstring(argv[1]), mode == L"missing-nearby-prefabs", mode == L"game-info");
    }
    catch (const std::exception& error) {
        std::cerr << error.what() << std::endl;
        return 1;
    }
}
