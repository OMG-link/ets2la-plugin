cmake_minimum_required(VERSION 3.15)

set(PLUGIN_VERSION_MAJOR 1)
set(PLUGIN_VERSION_MINOR 62)
set(PLUGIN_VERSION_PATCH 0)

set(GAME_VERSION_MAJOR 1)
set(GAME_VERSION_MINOR 62)
set(GAME_VERSION_PATCH x)

project(ets2la_plugin VERSION ${PLUGIN_VERSION_MAJOR}.${PLUGIN_VERSION_MINOR}.${PLUGIN_VERSION_PATCH})

add_library(${CMAKE_PROJECT_NAME} SHARED)

target_sources(${CMAKE_PROJECT_NAME} PRIVATE
    ./src/core.cpp
    ./src/main.cpp

    ./src/memory/memory_utils.shared.cpp
    ./src/memory/virtual/memory_handler.cpp

    ./src/prism/common.cpp
    ./src/prism/game_actor.cpp
    ./src/prism/camera/camera_manager.cpp
    ./src/prism/controllers/base_ctrl.cpp
    ./src/prism/controllers/game_ctrl.cpp
    ./src/prism/navigation/gps_manager.cpp
    ./src/prism/traffic/game_traffic.cpp
    ./src/prism/vehicles/game_trailer_actor.cpp
    ./src/prism/vehicles/game_physics_vehicle.cpp
    ./src/prism/vehicles/vehicle_shared.cpp
    ./src/prism/input/input_mix.cpp

    ./src/processing/traffic.cpp
)

if (WIN32)
    add_library(game_pipe_sender OBJECT src/game_pipe_sender.cpp)
    target_compile_features(game_pipe_sender PUBLIC cxx_std_17)
    set_target_properties(game_pipe_sender PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_sources(${CMAKE_PROJECT_NAME} PRIVATE $<TARGET_OBJECTS:game_pipe_sender>)

    add_library(navigation_game_transport OBJECT
        src/navigation_game_fields.cpp src/navigation_game_sources.cpp src/prism/common.cpp)
    target_include_directories(navigation_game_transport PRIVATE src vendor/scs_sdk/include)
    target_compile_features(navigation_game_transport PUBLIC cxx_std_20)
    set_target_properties(navigation_game_transport PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

    set(navigation_game_startup_sources
        src/navigation_game_main.cpp
        src/navigation_game_info.cpp
        src/prism/controllers/base_ctrl.cpp src/prism/controllers/game_ctrl.cpp
        src/prism/navigation/gps_manager.cpp src/prism/traffic/game_traffic.cpp)
    set(navigation_game_protocol_sources src/navigation_game_protocol.cpp src/navigation_game_session.cpp)
    add_library(navigation_game SHARED
        ${navigation_game_startup_sources} ${navigation_game_protocol_sources}
        src/memory/memory_utils.shared.cpp src/memory/memory_utils.win32.cpp
        navigation_game.def $<TARGET_OBJECTS:game_pipe_sender> $<TARGET_OBJECTS:navigation_game_transport>)
    target_include_directories(navigation_game PRIVATE src vendor/scs_sdk/include)
    target_compile_definitions(navigation_game PRIVATE LINK_ETS2_NAV_GAME)
    target_compile_features(navigation_game PRIVATE cxx_std_20)
    target_link_libraries(navigation_game PRIVATE Version Shell32 Ole32)
    set_target_properties(navigation_game PROPERTIES OUTPUT_NAME "LinkEts2Nav.Game"
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

    add_executable(game_pipe_sender_test tests/game_pipe_sender_test.cpp $<TARGET_OBJECTS:game_pipe_sender>)
    target_include_directories(game_pipe_sender_test PRIVATE src)
    target_compile_features(game_pipe_sender_test PRIVATE cxx_std_17)
    set_target_properties(game_pipe_sender_test PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_executable(navigation_game_sender_test tests/navigation_game_sender_test.cpp
        ${navigation_game_startup_sources} ${navigation_game_protocol_sources}
        $<TARGET_OBJECTS:game_pipe_sender> $<TARGET_OBJECTS:navigation_game_transport>)
    target_include_directories(navigation_game_sender_test PRIVATE src tests vendor/scs_sdk/include)
    target_compile_definitions(navigation_game_sender_test PRIVATE LINK_ETS2_NAV_GAME LINK_ETS2_NAV_GAME_PROBE)
    target_compile_features(navigation_game_sender_test PRIVATE cxx_std_20)
    target_link_libraries(navigation_game_sender_test PRIVATE Version Shell32 Ole32)
    set_target_properties(navigation_game_sender_test PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    add_custom_target(game_communication_tests DEPENDS game_pipe_sender_test navigation_game_sender_test)
    if (MSVC)
        target_compile_options(navigation_game PRIVATE /EHsc)
        target_compile_options(navigation_game_transport PRIVATE /EHsc)
        target_compile_options(game_pipe_sender PRIVATE /EHsc)
        target_compile_options(game_pipe_sender_test PRIVATE /EHsc)
        target_compile_options(navigation_game_sender_test PRIVATE /EHsc)
    endif()

    target_sources(${CMAKE_PROJECT_NAME} PRIVATE
        ./src/memory/memory_utils.win32.cpp
    )
elseif (UNIX AND NOT APPLE)
    target_sources(${CMAKE_PROJECT_NAME} PRIVATE
        ./src/memory/memory_utils.linux.cpp
    )
endif()

configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/version.hpp.in
    ${CMAKE_CURRENT_SOURCE_DIR}/src/version.hpp
)

if (WIN32)
    configure_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/version.rc.in
        ${CMAKE_CURRENT_BINARY_DIR}/version.rc
    )
    target_sources(${CMAKE_PROJECT_NAME} PRIVATE
        ${CMAKE_CURRENT_BINARY_DIR}/version.rc
        ${CMAKE_CURRENT_SOURCE_DIR}/ets2la_plugin.def
    )

endif()

target_compile_features(${CMAKE_PROJECT_NAME} PUBLIC cxx_std_17)

if (WIN32)
    target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE ETS2LA_PLUGIN_EXPORTS UNICODE _UNICODE)
    set_target_properties(${CMAKE_PROJECT_NAME} PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
elseif(UNIX)
    target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE $<$<CONFIG:Debug>:_DEBUG=1>)
    if (NOT APPLE)
        target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE rt)
    endif()
endif()

add_subdirectory(vendor)

target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE src vendor/scs_sdk/include)

target_link_libraries(${CMAKE_PROJECT_NAME} PRIVATE fmt::fmt-header-only)
