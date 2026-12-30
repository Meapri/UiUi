# The platform services UiUi itself is compiled with on Linux, in place of Source/**/Unsupported*.cpp:
# PNG, JPEG and SVG images, vector symbols, resource locations and the locale's writing direction.
#
#     elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
#         include(Platform/Linux/cmake/PlatformSources.cmake)
#         uiui_linux_platform_sources(UiUi)
#
# The host (UiUiLinuxHost) comes from `add_subdirectory(Platform/Linux)` after UiUi is defined.
set(UIUI_LINUX_DIR "${CMAKE_CURRENT_LIST_DIR}/..")

function(uiui_linux_platform_sources target)
    find_package(PkgConfig REQUIRED)
    # Global targets: a static library's dependencies are linked by the directories that use it.
    pkg_check_modules(UIUI_LINUX_IMAGES REQUIRED IMPORTED_TARGET GLOBAL
        "cairo>=1.16" "librsvg-2.0>=2.52" libturbojpeg)
    target_sources(${target} PRIVATE
        "${UIUI_LINUX_DIR}/src/platform/DefaultWritingDirection.cpp"
        "${UIUI_LINUX_DIR}/src/platform/ImageDecoder.cpp"
        "${UIUI_LINUX_DIR}/src/platform/PathRasterizer.cpp"
        "${UIUI_LINUX_DIR}/src/platform/ResourceLocation.cpp"
    )
    target_include_directories(${target} PUBLIC "${UIUI_LINUX_DIR}/include")
    target_link_libraries(${target} PRIVATE PkgConfig::UIUI_LINUX_IMAGES)
endfunction()
