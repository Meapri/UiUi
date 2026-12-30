# uiui-kitgallery: UiUi's controls in a native Wayland window (README.md).
add_executable(uiui-kitgallery
    GalleryView.cpp
    LensStage.cpp
    main.cpp
)
target_compile_options(uiui-kitgallery PRIVATE -Wall -Wextra)
# UiUi's own headers do not answer to these warnings.
target_include_directories(uiui-kitgallery SYSTEM PRIVATE
    $<TARGET_PROPERTY:UiUi,INTERFACE_INCLUDE_DIRECTORIES>
    $<TARGET_PROPERTY:IPRCore,INTERFACE_INCLUDE_DIRECTORIES>
)
target_link_libraries(uiui-kitgallery PRIVATE UiUi::LinuxHost)
set_target_properties(uiui-kitgallery PROPERTIES CXX_EXTENSIONS OFF)
install(TARGETS uiui-kitgallery RUNTIME DESTINATION bin)
