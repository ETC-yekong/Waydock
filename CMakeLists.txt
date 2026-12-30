cmake_minimum_required(VERSION 3.16)
project(waydock VERSION 0.1.5.1 LANGUAGES C)

set(WAYDOCK_VERSION "0.1.5.1-dev")
add_compile_definitions(WAYDOCK_VERSION="${WAYDOCK_VERSION}")

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

add_compile_options(-Wall -Wextra)

find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND REQUIRED wayland-client)
pkg_check_modules(CAIRO REQUIRED cairo)
pkg_check_modules(GLIB REQUIRED glib-2.0)
pkg_check_modules(RSVG REQUIRED librsvg-2.0)
pkg_check_modules(XKBCOMMON REQUIRED xkbcommon)
pkg_check_modules(FONTCONFIG REQUIRED fontconfig)

# ---- Protocol code generation ----
set(PROTOCOL_DIR ${CMAKE_CURRENT_SOURCE_DIR}/protocols)
set(GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/gen)
file(MAKE_DIRECTORY ${GEN_DIR})

set(PROTOCOLS
    wlr-layer-shell-unstable-v1
    wlr-foreign-toplevel-management-unstable-v1
    xdg-output-unstable-v1
    xdg-shell
)

set(PROTO_SRCS "")
foreach(proto ${PROTOCOLS})
    set(xml ${PROTOCOL_DIR}/${proto}.xml)
    set(header ${GEN_DIR}/${proto}-client-protocol.h)
    set(source ${GEN_DIR}/${proto}-protocol.c)
    add_custom_command(
        OUTPUT ${header} ${source}
        COMMAND wayland-scanner client-header ${xml} ${header}
        COMMAND wayland-scanner private-code ${xml} ${source}
        DEPENDS ${xml}
        COMMENT "Generating ${proto} bindings"
        VERBATIM
    )
    list(APPEND PROTO_SRCS ${source})
endforeach()

# ---- Sources ----
set(SOURCES
    src/main.c
    src/wayland.c
    src/dock.c
    src/details.c
    src/menu.c
    src/settings.c
    src/logo.c
    src/app.c
    src/icon.c
    src/toplevel.c
    src/config.c
    src/text.c
    src/update.c
    ${PROTO_SRCS}
)

add_executable(waydock ${SOURCES})

target_include_directories(waydock PRIVATE
    ${GEN_DIR}
    src
    ${WAYLAND_INCLUDE_DIRS}
    ${CAIRO_INCLUDE_DIRS}
    ${GLIB_INCLUDE_DIRS}
    ${RSVG_INCLUDE_DIRS}
    ${XKBCOMMON_INCLUDE_DIRS}
    ${FONTCONFIG_INCLUDE_DIRS}
)

target_link_libraries(waydock
    ${WAYLAND_LIBRARIES}
    ${CAIRO_LIBRARIES}
    ${GLIB_LIBRARIES}
    ${RSVG_LIBRARIES}
    ${XKBCOMMON_LIBRARIES}
    ${FONTCONFIG_LIBRARIES}
    m
)

install(TARGETS waydock RUNTIME DESTINATION bin)
install(FILES packaging/waydock.conf DESTINATION share/waydock)
