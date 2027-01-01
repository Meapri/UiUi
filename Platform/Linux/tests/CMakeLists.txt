add_executable(uiui-linux-core-tests unit/CoreTests.cpp)
add_executable(uiui-probe e2e/probe.cpp)
add_executable(uiui-inject support/inject.cpp)
add_executable(uiui-record support/record.cpp)
uiui_wayland_protocols(uiui-inject
    "${CMAKE_CURRENT_SOURCE_DIR}/support/virtual-keyboard-unstable-v1.xml"
    "${CMAKE_CURRENT_SOURCE_DIR}/support/wlr-virtual-pointer-unstable-v1.xml"
)
uiui_wayland_protocols(uiui-record "${CMAKE_CURRENT_SOURCE_DIR}/support/wlr-screencopy-unstable-v1.xml")
foreach(target uiui-linux-core-tests uiui-probe uiui-inject uiui-record)
    target_include_directories(${target} PRIVATE support)
    target_compile_options(${target} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra>)
    target_link_libraries(${target} PRIVATE UiUiWayland)
endforeach()
add_test(NAME UiUiLinuxCoreTests COMMAND uiui-linux-core-tests)

# The glass of a panel in every frame, against a compositor in the test itself.
pkg_check_modules(UIUI_WAYLAND_SERVER REQUIRED IMPORTED_TARGET wayland-server)
foreach(xml lumen-glass-v1 wlr-layer-shell-unstable-v1)
    set(source "${CMAKE_CURRENT_SOURCE_DIR}/../protocols/${xml}.xml")
    set(header "${UIUI_PROTOCOL_DIR}/${xml}-server-protocol.h")
    add_custom_command(OUTPUT "${header}"
        COMMAND "${UIUI_WAYLAND_SCANNER}" server-header "${source}" "${header}"
        DEPENDS "${source}" VERBATIM)
    list(APPEND UIUI_GLASS_SERVER_HEADERS "${header}")
endforeach()
# One target generates them for all who include support/GlassCompositor.h.
add_custom_target(uiui-linux-glass-server-headers DEPENDS ${UIUI_GLASS_SERVER_HEADERS})
function(uiui_linux_glass_compositor target)
    add_dependencies(${target} uiui-linux-glass-server-headers)
    target_include_directories(${target} PRIVATE support)
    target_include_directories(${target} SYSTEM PRIVATE "${UIUI_PROTOCOL_DIR}")
    target_compile_options(${target} PRIVATE -Wall -Wextra)
    target_link_libraries(${target} PRIVATE PkgConfig::UIUI_WAYLAND_SERVER)
endfunction()
add_executable(uiui-linux-glass-handover-tests unit/GlassHandoverTests.cpp)
uiui_linux_glass_compositor(uiui-linux-glass-handover-tests)
target_link_libraries(uiui-linux-glass-handover-tests PRIVATE UiUiWayland)
add_test(NAME UiUiLinuxGlassHandoverTests COMMAND uiui-linux-glass-handover-tests)

# What the compositor sees behind the glass, on its way to the surface's owner.
add_executable(uiui-linux-backdrop-tone-tests unit/BackdropToneTests.cpp)
uiui_linux_glass_compositor(uiui-linux-backdrop-tone-tests)
target_link_libraries(uiui-linux-backdrop-tone-tests PRIVATE UiUiWayland)
add_test(NAME UiUiLinuxBackdropToneTests COMMAND uiui-linux-backdrop-tone-tests)

# What a session lock sends, and when, against another compositor in the test itself.
add_executable(uiui-linux-session-lock-tests unit/SessionLockTests.cpp)
set(source "${UIUI_WAYLAND_PROTOCOLS_DIR}/staging/ext-session-lock/ext-session-lock-v1.xml")
set(header "${UIUI_PROTOCOL_DIR}/ext-session-lock-v1-server-protocol.h")
add_custom_command(OUTPUT "${header}"
    COMMAND "${UIUI_WAYLAND_SCANNER}" server-header "${source}" "${header}"
    DEPENDS "${source}" VERBATIM)
target_sources(uiui-linux-session-lock-tests PRIVATE "${header}")
target_include_directories(uiui-linux-session-lock-tests PRIVATE support)
target_include_directories(uiui-linux-session-lock-tests SYSTEM PRIVATE "${UIUI_PROTOCOL_DIR}")
target_compile_options(uiui-linux-session-lock-tests PRIVATE -Wall -Wextra)
target_link_libraries(uiui-linux-session-lock-tests PRIVATE UiUiWayland PkgConfig::UIUI_WAYLAND_SERVER)
add_test(NAME UiUiLinuxSessionLockTests COMMAND uiui-linux-session-lock-tests)

if(TARGET UiUiLinuxHost)
    add_executable(uiui-linux-platform-tests unit/PlatformTests.cpp)
    target_include_directories(uiui-linux-platform-tests PRIVATE support)
    uiui_linux_use_internals(uiui-linux-platform-tests)
    target_compile_options(uiui-linux-platform-tests PRIVATE -Wall -Wextra)
    target_link_libraries(uiui-linux-platform-tests PRIVATE UiUi PkgConfig::UIUI_LINUX_IMAGES)
    add_test(NAME UiUiLinuxPlatformTests COMMAND uiui-linux-platform-tests)

    add_executable(uiui-linux-text-field-tests unit/LinuxTextFieldTests.cpp)
    target_include_directories(uiui-linux-text-field-tests PRIVATE support)
    uiui_linux_use_internals(uiui-linux-text-field-tests)
    target_compile_options(uiui-linux-text-field-tests PRIVATE -Wall -Wextra)
    target_link_libraries(uiui-linux-text-field-tests PRIVATE UiUiLinuxHost)
    add_test(NAME UiUiLinuxTextFieldTests COMMAND uiui-linux-text-field-tests)

    add_executable(uiui-linux-glass-collector-tests unit/GlassCollectorTests.cpp)
    target_include_directories(uiui-linux-glass-collector-tests PRIVATE support ../src)
    uiui_linux_use_internals(uiui-linux-glass-collector-tests)
    target_compile_options(uiui-linux-glass-collector-tests PRIVATE -Wall -Wextra)
    target_link_libraries(uiui-linux-glass-collector-tests PRIVATE UiUiLinuxHost)
    add_test(NAME UiUiLinuxGlassCollectorTests COMMAND uiui-linux-glass-collector-tests)

    # And from there to the appearance of a scene.
    add_executable(uiui-linux-adaptive-appearance-tests unit/AdaptiveAppearanceTests.cpp)
    uiui_linux_glass_compositor(uiui-linux-adaptive-appearance-tests)
    uiui_linux_use_internals(uiui-linux-adaptive-appearance-tests)
    target_link_libraries(uiui-linux-adaptive-appearance-tests PRIVATE UiUiLinuxHost)
    add_test(NAME UiUiLinuxAdaptiveAppearanceTests COMMAND uiui-linux-adaptive-appearance-tests)

    # A mouse from a compositor to the controls of a scene.
    add_executable(uiui-linux-pointer-input-tests unit/PointerInputTests.cpp)
    uiui_linux_glass_compositor(uiui-linux-pointer-input-tests)
    uiui_linux_use_internals(uiui-linux-pointer-input-tests)
    target_link_libraries(uiui-linux-pointer-input-tests PRIVATE UiUiLinuxHost)
    add_test(NAME UiUiLinuxPointerInputTests COMMAND uiui-linux-pointer-input-tests)

    add_executable(uiui-host e2e/host.cpp)
    target_include_directories(uiui-host PRIVATE support)
    uiui_linux_use_internals(uiui-host)
    target_compile_options(uiui-host PRIVATE -Wall -Wextra)
    target_link_libraries(uiui-host PRIVATE UiUiLinuxHost)

    add_executable(uiui-lock e2e/lock.cpp)
    uiui_linux_use_internals(uiui-lock)
    target_compile_options(uiui-lock PRIVATE -Wall -Wextra)
    target_link_libraries(uiui-lock PRIVATE UiUiLinuxHost)
endif()

# Gives Hyprland's headless backend the render node (see e2e/sandbox.sh).
add_library(uiui-headless-gpu MODULE e2e/headless_gpu.c)
set_target_properties(uiui-headless-gpu PROPERTIES PREFIX "" OUTPUT_NAME headless_gpu)

# Every scene in its own private Hyprland, with the real glass plugin and input method (e2e/sandbox.sh).
# Needs them, Hyprland, bubblewrap, grim and a GPU, so it is not part of the default run.
option(UIUI_LINUX_COMPOSITOR_TESTS "Add the nested compositor tests to ctest" OFF)
if(UIUI_LINUX_COMPOSITOR_TESTS)
    add_test(NAME UiUiLinuxCompositorTests COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/e2e/run.sh"
        "${CMAKE_CURRENT_BINARY_DIR}/.." "${CMAKE_CURRENT_BINARY_DIR}/e2e-output")
    set_tests_properties(UiUiLinuxCompositorTests PROPERTIES RUN_SERIAL TRUE)
endif()
