#pragma once

#include "navigation_game_protocol.hpp"

namespace ets2la_plugin::prism {
template<class T> class array_t;
class kdop_item_t;
class traffic_object_t;
class route_task_t;
}

namespace link_ets2_nav {
Route collect_route(const ets2la_plugin::prism::route_task_t* task);
Lights collect_lights(
    const ets2la_plugin::prism::array_t<ets2la_plugin::prism::kdop_item_t*>* nearby,
    const ets2la_plugin::prism::array_t<ets2la_plugin::prism::traffic_object_t*>* objects);
}
