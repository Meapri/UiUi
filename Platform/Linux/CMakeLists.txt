# The Linux host. Builds alone (`cmake -S Platform/Linux -B build`): the Wayland core needs neither UiUi nor
# IPR. Inside the UiUi build it also provides the UiUi host and the IPR Vulkan backend.
cmake_minimum_required(VERSION 3.20)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(UiUiLinux VERSION 0.1.0 LANGUAGES C CXX)
    set(UIUI_LINUX_TESTS_DEFAULT ON)
else()
    enable_language(C)
    set(UIUI_LINUX_TESTS_DEFAULT OFF)
endif()
option(UIUI_LINUX_BUILD_TESTS "Build the Linux host's unit and compositor tests" ${UIUI_LINUX_TESTS_DEFAULT})

find_package(PkgConfig REQUIRED)
# Global: applications outside this directory link it through the host's static library.
pkg_check_modules(UIUI_WAYLAND REQUIRED IMPORTED_TARGET GLOBAL "wayland-client>=1.22" xkbcommon)
pkg_check_modules(UIUI_WAYLAND_PROTOCOLS REQUIRED "wayland-protocols>=1.32")
pkg_get_variable(UIUI_WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
pkg_get_variable(UIUI_WAYLAND_SCANNER wayland-scanner wayland_scanner)

set(UIUI_PROTOCOL_DIR "${CMAKE_CURRENT_BINARY_DIR}/protocols")
file(MAKE_DIRECTORY "${UIUI_PROTOCOL_DIR}")

# Adds the client code of each protocol XML to `target`, whose sources then include
# "<name>-client-protocol.h".
function(uiui_wayland_protocols target)
    foreach(xml IN LISTS ARGN)
        get_filename_component(name "${xml}" NAME_WE)
        set(header "${UIUI_PROTOCOL_DIR}/${name}-client-protocol.h")
        set(code "${UIUI_PROTOCOL_DIR}/${name}-protocol.c")
        add_custom_command(OUTPUT "${header}"
            COMMAND "${UIUI_WAYLAND_SCANNER}" client-header "${xml}" "${header}"
            DEPENDS "${xml}" VERBATIM)
        add_custom_command(OUTPUT "${code}"
            COMMAND "${UIUI_WAYLAND_SCANNER}" private-code "${xml}" "${code}"
            DEPENDS "${xml}" VERBATIM)
        target_sources(${target} PRIVATE "${header}" "${code}")
    endforeach()
    target_include_directories(${target} SYSTEM PRIVATE "${UIUI_PROTOCOL_DIR}")
endfunction()

add_library(UiUiWayland STATIC
    src/EventLoop.cpp
    src/LinuxSurface.cpp
    src/LumenGlassClient.cpp
    src/Seat.cpp
    src/SessionLock.cpp
    src/WaylandApp.cpp
)
add_library(UiUi::Wayland ALIAS UiUiWayland)
uiui_wayland_protocols(UiUiWayland
    "${UIUI_WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml"
    "${UIUI_WAYLAND_PROTOCOLS_DIR}/stable/viewporter/viewporter.xml"
    # cursor-shape-v1 refers to tablet tools.
    "${UIUI_WAYLAND_PROTOCOLS_DIR}/stable/tablet/tablet-v2.xml"
    "${UIUI_WAYLAND_PROTOCOLS_DIR}/staging/cursor-shape/cursor-shape-v1.xml"
    "${UIUI_WAYLAND_PROTOCOLS_DIR}/staging/ext-session-lock/ext-session-lock-v1.xml"
    "${UIUI_WAYLAND_PROTOCOLS_DIR}/staging/fractional-scale/fractional-scale-v1.xml"
    "${UIUI_WAYLAND_PROTOCOLS_DIR}/unstable/text-input/text-input-unstable-v3.xml"
    "${UIUI_WAYLAND_PROTOCOLS_DIR}/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml"
    "${UIUI_WAYLAND_PROTOCOLS_DIR}/unstable/xdg-output/xdg-output-unstable-v1.xml"
    "${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-layer-shell-unstable-v1.xml"
    "${CMAKE_CURRENT_SOURCE_DIR}/protocols/lumen-glass-v1.xml"
)
target_compile_features(UiUiWayland PUBLIC cxx_std_20)
target_compile_options(UiUiWayland PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra>)
target_include_directories(UiUiWayland PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" PRIVATE src)
target_link_libraries(UiUiWayland PUBLIC PkgConfig::UIUI_WAYLAND)
set_target_properties(UiUiWayland PROPERTIES CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)

# The UiUi scene host and IPR's Vulkan renderer behind it.
if(TARGET UiUi AND TARGET IPRVulkan)
    add_library(UiUiLinuxHost STATIC
        src/GlassCollector.cpp
        src/IprVulkanSurfaceBackend.cpp
        src/LinuxTextField.cpp
        src/UiUiLinuxHost.cpp
    )
    add_library(UiUi::LinuxHost ALIAS UiUiLinuxHost)
    target_compile_options(UiUiLinuxHost PRIVATE -Wall -Wextra)
    target_include_directories(UiUiLinuxHost PRIVATE src)
    # The host reads the glass groups of VisualEffectView (Source/Glass). As system directories, UiUi's and
    # IPR's headers do not answer to this target's warnings.
    function(uiui_linux_use_internals target)
        target_include_directories(${target} SYSTEM PRIVATE "${UiUi_SOURCE_DIR}"
            $<TARGET_PROPERTY:UiUi,INTERFACE_INCLUDE_DIRECTORIES>
            $<TARGET_PROPERTY:IPRCore,INTERFACE_INCLUDE_DIRECTORIES>
            $<TARGET_PROPERTY:IPRVulkan,INTERFACE_INCLUDE_DIRECTORIES>)
    endfunction()
    uiui_linux_use_internals(UiUiLinuxHost)
    target_link_libraries(UiUiLinuxHost PUBLIC UiUi UiUiWayland IPRVulkan)
    set_target_properties(UiUiLinuxHost PROPERTIES CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
endif()

if(UIUI_LINUX_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
