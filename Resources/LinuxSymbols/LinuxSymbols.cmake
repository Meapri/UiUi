# The system symbols of UiUi's Linux build.
#
#     include(Resources/LinuxSymbols/LinuxSymbols.cmake)
#     uiui_add_linux_symbols(UiUi)
#
# compiles the drawings in Symbols/ into the target, which can then include "LinuxSymbols.h" and is
# compiled with UIUI_LINUX_SYSTEM_RESOURCES=1. Building needs Python 3 and the FreeType library.
include_guard(GLOBAL)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(UIUI_LINUX_SYMBOL_WEIGHTS "light,regular,medium,semibold,bold" CACHE STRING
    "Weights of the bundled Linux symbols; the nearest stands in for one that is left out")
set(UIUI_LINUX_SYMBOLS_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}")
get_filename_component(UIUI_LINUX_SYMBOLS_COMPILER
    "${CMAKE_CURRENT_LIST_DIR}/../../script/resources/build_resources.py" ABSOLUTE)

function(uiui_add_linux_symbols target)
    set(manifest "${UIUI_LINUX_SYMBOLS_DIRECTORY}/LinuxSymbols.json")
    set(outliner "${UIUI_LINUX_SYMBOLS_DIRECTORY}/build_symbols.py")
    set(outlines "${CMAKE_CURRENT_BINARY_DIR}/LinuxSymbols/Outlines")
    set(archive "${CMAKE_CURRENT_BINARY_DIR}/LinuxSymbols/LinuxSymbols.resources")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${manifest}")
    execute_process(
        COMMAND "${Python3_EXECUTABLE}" "${outliner}" --list-inputs
        OUTPUT_VARIABLE drawings
        ERROR_VARIABLE error
        RESULT_VARIABLE result
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Invalid Linux symbols: ${error}")
    endif()
    add_custom_command(OUTPUT "${archive}"
        COMMAND "${Python3_EXECUTABLE}" "${outliner}" --output "${outlines}"
            --weights "${UIUI_LINUX_SYMBOL_WEIGHTS}"
        COMMAND "${Python3_EXECUTABLE}" "${UIUI_LINUX_SYMBOLS_COMPILER}" "${manifest}"
            --symbols "${outlines}" --weights "${UIUI_LINUX_SYMBOL_WEIGHTS}" --output "${archive}"
        COMMAND "${Python3_EXECUTABLE}" "${outliner}" --dedup-archive "${archive}"
        # The compiler leaves an unchanged archive alone.
        COMMAND "${CMAKE_COMMAND}" -E touch "${archive}"
        DEPENDS "${manifest}" ${drawings} "${outliner}" "${UIUI_LINUX_SYMBOLS_COMPILER}"
        COMMENT "Outlining the Linux system symbols"
        VERBATIM)
    set(source "${UIUI_LINUX_SYMBOLS_DIRECTORY}/LinuxSymbols.cpp")
    # The archive is a source of the target too, so the file that includes it is compiled after it.
    target_sources(${target} PRIVATE "${source}" "${archive}")
    set_source_files_properties("${archive}" PROPERTIES GENERATED TRUE HEADER_FILE_ONLY TRUE)
    set_source_files_properties("${source}" PROPERTIES
        OBJECT_DEPENDS "${archive}"
        COMPILE_DEFINITIONS "UIUI_LINUX_SYMBOLS_ARCHIVE=\"${archive}\"")
    target_include_directories(${target} PRIVATE "${UIUI_LINUX_SYMBOLS_DIRECTORY}")
    target_compile_definitions(${target} PRIVATE UIUI_LINUX_SYSTEM_RESOURCES=1)
endfunction()
