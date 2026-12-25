cmake_minimum_required(VERSION 3.22)
project(SlipperSteve LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(SLIPPERSTEVE_BUILD_CLIENT "Build SlipperSteve client binary" ON)
option(SLIPPERSTEVE_BUILD_TESTS "Build SlipperSteve unit tests" ON)

add_compile_options(
    -Wall -Wextra -Wno-missing-field-initializers
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
)

find_package(ZLIB REQUIRED)

if(SLIPPERSTEVE_BUILD_TESTS)
    add_executable(slippersteve_tests
        tests/test_core.cpp
        src/render/greedy_mesher.cpp
        src/net/packet_framer.cpp
        src/world/block_palette.cpp
        src/world/chunk_world.cpp
        src/world/chunk_mesher.cpp
        src/physics/collision.cpp
        src/physics/player_physics.cpp
        src/game/inventory.cpp
        src/game/server_list.cpp
        src/game/entities.cpp
        src/game/combat.cpp
        src/game/hud_state.cpp
        src/audio/sound_cues.cpp
        src/render/item_atlas.cpp
    )
    target_include_directories(slippersteve_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_link_libraries(slippersteve_tests PRIVATE ZLIB::ZLIB pthread dl)
endif()

if(SLIPPERSTEVE_BUILD_CLIENT)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
    pkg_check_modules(WAYLAND_EGL REQUIRED IMPORTED_TARGET wayland-egl)
    pkg_check_modules(XKBCOMMON REQUIRED IMPORTED_TARGET xkbcommon)
    pkg_check_modules(EGL REQUIRED IMPORTED_TARGET egl)
    pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
    find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)

    set(PROTO_DIR "${CMAKE_CURRENT_BINARY_DIR}/protocols")
    file(MAKE_DIRECTORY "${PROTO_DIR}")

    function(add_wayland_protocol NAME XML_REL)
        set(XML_PATH "${WAYLAND_PROTOCOLS_DIR}/${XML_REL}")
        set(HDR "${PROTO_DIR}/${NAME}-client-protocol.h")
        set(SRC "${PROTO_DIR}/${NAME}-protocol.c")
        add_custom_command(
            OUTPUT "${HDR}"
            COMMAND "${WAYLAND_SCANNER}" client-header "${XML_PATH}" "${HDR}"
            DEPENDS "${XML_PATH}"
            COMMENT "Generating ${NAME} client header"
        )
        add_custom_command(
            OUTPUT "${SRC}"
            COMMAND "${WAYLAND_SCANNER}" private-code "${XML_PATH}" "${SRC}"
            DEPENDS "${XML_PATH}"
            COMMENT "Generating ${NAME} protocol code"
        )
        list(APPEND PROTO_SRCS "${SRC}" "${HDR}")
        set(PROTO_SRCS "${PROTO_SRCS}" PARENT_SCOPE)
    endfunction()

    function(add_local_wayland_protocol NAME XML_ABS)
        set(HDR "${PROTO_DIR}/${NAME}-client-protocol.h")
        set(SRC "${PROTO_DIR}/${NAME}-protocol.c")
        add_custom_command(
            OUTPUT "${HDR}"
            COMMAND "${WAYLAND_SCANNER}" client-header "${XML_ABS}" "${HDR}"
            DEPENDS "${XML_ABS}"
            COMMENT "Generating ${NAME} client header"
        )
        add_custom_command(
            OUTPUT "${SRC}"
            COMMAND "${WAYLAND_SCANNER}" private-code "${XML_ABS}" "${SRC}"
            DEPENDS "${XML_ABS}"
            COMMENT "Generating ${NAME} protocol code"
        )
        list(APPEND PROTO_SRCS "${SRC}" "${HDR}")
        set(PROTO_SRCS "${PROTO_SRCS}" PARENT_SCOPE)
    endfunction()

    set(PROTO_SRCS "")
    add_wayland_protocol("xdg-shell" "stable/xdg-shell/xdg-shell.xml")
    add_wayland_protocol("relative-pointer-unstable-v1" "unstable/relative-pointer/relative-pointer-unstable-v1.xml")
    add_wayland_protocol("pointer-constraints-unstable-v1" "unstable/pointer-constraints/pointer-constraints-unstable-v1.xml")
    add_wayland_protocol("tearing-control-v1" "staging/tearing-control/tearing-control-v1.xml")
    add_wayland_protocol("viewporter" "stable/viewporter/viewporter.xml")
    add_local_wayland_protocol("wlr-output-management-unstable-v1" "${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-output-management-unstable-v1.xml")

    add_executable(slippersteve
        src/main.cpp
        src/platform/wayland_window.cpp
        src/render/gl_loader.cpp
        src/render/greedy_mesher.cpp
        src/render/world_renderer.cpp
        src/render/entity_renderer.cpp
        src/render/hud_renderer.cpp
        src/render/item_atlas.cpp
        src/net/packet_framer.cpp
        src/net/net_client.cpp
        src/game/inventory.cpp
        src/game/server_list.cpp
        src/game/entities.cpp
        src/game/combat.cpp
        src/game/hud_state.cpp
        src/audio/sound_cues.cpp
        src/game/session.cpp
        src/world/block_palette.cpp
        src/world/chunk_world.cpp
        src/world/chunk_mesher.cpp
        src/physics/collision.cpp
        src/physics/player_physics.cpp
        src/bench/arena_scene.cpp
        ${PROTO_SRCS}
    )
    target_include_directories(slippersteve PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${PROTO_DIR}
    )
    target_link_libraries(slippersteve PRIVATE
        PkgConfig::WAYLAND_CLIENT
        PkgConfig::WAYLAND_EGL
        PkgConfig::XKBCOMMON
        PkgConfig::EGL
        ZLIB::ZLIB
        dl
        pthread
    )
    target_link_options(slippersteve PRIVATE -Wl,--as-needed)
endif()
