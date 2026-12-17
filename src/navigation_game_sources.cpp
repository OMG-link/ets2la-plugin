#include "navigation_game_sources.hpp"

#include "prism/management/item/node_item.hpp"
#include "prism/management/item/prefab_item.hpp"
#include "prism/management/item/segment.hpp"
#include "prism/management/item/semaphore_instance.hpp"
#include "prism/navigation/route_task.hpp"
#include "prism/traffic/objects/traffic_light.hpp"
#include "prism/traffic/objects/traffic_semaphore_actor.hpp"

#include <unordered_set>

namespace link_ets2_nav {
namespace prism = ets2la_plugin::prism;
namespace {

template<class T>
bool readable(const prism::array_t<T>* items)
{
    return items && (items->size == 0 || items->value);
}

bool add_light(std::vector<Light>& lights, const prism::traffic_object_t* object, std::optional<LightId> id)
{
    if (!object || object->get_type() != prism::ETrafficObjectType::traffic_semaphore_actor)
        return false;
    const auto actor = static_cast<const prism::traffic_semaphore_actor_t*>(object);
    const auto rule = actor->traffic_rule;
    if (!rule || rule->get_type() != prism::ETrafficObjectType::traffic_light)
        return false;
    const auto position = actor->placement.to_global_position();
    const auto& rotation = actor->placement.rot;
    lights.push_back({id, position.x, position.y, position.z, rotation.x, rotation.y, rotation.z, rotation.w,
        rule->state, rule->state_time_remaining});
    return true;
}

}

Route collect_route(const prism::route_task_t* task)
{
    std::vector<RouteNode> route;
    if (task) {
        const auto& items = task->physical_route_items;
        if (!readable(&items))
            return {};
        route.reserve(items.size);
        for (std::uint64_t i = 0; i < items.size; ++i) {
            const auto& item = items.value[i];
            if (!item.node)
                return {};
            route.push_back({item.node->uid, item.total_distance_till_end, item.total_time_till_end});
        }
    }
    return route;
}

Lights collect_lights(const prism::array_t<prism::kdop_item_t*>* nearby,
    const prism::array_t<prism::traffic_object_t*>* objects)
{
    if (!readable(nearby) || !readable(objects))
        return {};

    std::vector<Light> lights;
    std::unordered_set<const prism::traffic_object_t*> seen;
    for (std::uint64_t i = 0; i < nearby->size; ++i) {
        const auto item = nearby->value[i];
        if (!item || item->item_type != 4)
            continue;
        const auto prefab = static_cast<const prism::prefab_item_t*>(item);
        if (!prefab->segment)
            continue;
        const auto& instances = prefab->segment->semaphore_instances;
        if (!readable(&instances))
            return {};
        for (std::uint64_t index = 0; index < instances.size; ++index) {
            const auto& instance = instances.value[index];
            if (add_light(lights, instance.actor, LightId{prefab->uid, instance.id}))
                seen.insert(instance.actor);
        }
    }
    for (std::uint64_t i = 0; i < objects->size; ++i) {
        const auto object = objects->value[i];
        if (!seen.contains(object) && add_light(lights, object, {}))
            seen.insert(object);
    }
    return lights;
}

}
