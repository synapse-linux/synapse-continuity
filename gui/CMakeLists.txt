# SPDX-License-Identifier: MIT
# Cross-platform CMake build for Synapse Continuity Graphical Surfaces (Touch + Panel)
# Supports Linux (Wayland/X11), Windows (10/11 WS_EX_NOACTIVATE), and macOS (NSPanel),
# packaging all 64 pinned Synapse release locale catalogs.
cmake_minimum_required(VERSION 3.24)
project(synapse_continuity_touch VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Qml Quick QuickControls2 LinguistTools)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/i18n/locales.txt" CONTINUITY_LOCALES)
set(CONTINUITY_QM_FILES "")
set(CONTINUITY_QRC_ENTRIES "  <file alias=\"locales.txt\">${CMAKE_CURRENT_SOURCE_DIR}/i18n/locales.txt</file>\n")

foreach(LOCALE IN LISTS CONTINUITY_LOCALES)
    if(LOCALE STREQUAL "")
        continue()
    endif()
    set(QM_OUT "${CMAKE_CURRENT_BINARY_DIR}/i18n/synapse-continuity_${LOCALE}.qm")
    if(LOCALE STREQUAL "en_US" OR LOCALE STREQUAL "it_IT")
        set(TS_IN "${CMAKE_CURRENT_SOURCE_DIR}/i18n/synapse-continuity_${LOCALE}.ts")
        add_custom_command(
            OUTPUT "${QM_OUT}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/i18n"
            COMMAND Qt6::lrelease -silent -fail-on-unfinished -fail-on-invalid "${TS_IN}" -qm "${QM_OUT}"
            DEPENDS "${TS_IN}"
            VERBATIM
        )
    else()
        set(TS_GEN "${CMAKE_CURRENT_BINARY_DIR}/i18n/ts/synapse-continuity_${LOCALE}.ts")
        add_custom_command(
            OUTPUT "${QM_OUT}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/i18n/ts"
            COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/../tools/generate-fallback-catalog.py"
                    --locale "${LOCALE}"
                    --base "${CMAKE_CURRENT_SOURCE_DIR}/i18n/synapse-continuity_en_US.ts"
                    --output "${TS_GEN}"
            COMMAND Qt6::lrelease -silent -fail-on-invalid "${TS_GEN}" -qm "${QM_OUT}"
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/i18n/synapse-continuity_en_US.ts"
                    "${CMAKE_CURRENT_SOURCE_DIR}/../tools/generate-fallback-catalog.py"
            VERBATIM
        )
    endif()
    list(APPEND CONTINUITY_QM_FILES "${QM_OUT}")
    string(APPEND CONTINUITY_QRC_ENTRIES "  <file alias=\"synapse-continuity_${LOCALE}.qm\">${QM_OUT}</file>\n")
endforeach()

set(CONTINUITY_I18N_QRC "${CMAKE_CURRENT_BINARY_DIR}/continuity_i18n.qrc")
file(WRITE "${CONTINUITY_I18N_QRC}"
    "<!DOCTYPE RCC><RCC version=\"1.0\"><qresource prefix=\"/i18n\">\n${CONTINUITY_QRC_ENTRIES}</qresource></RCC>\n")
set_source_files_properties("${CONTINUITY_I18N_QRC}" PROPERTIES OBJECT_DEPENDS "${CONTINUITY_QM_FILES}")

add_executable(synapse-continuity-touch
    main.cpp
    localization.cpp
    localization.h
    theme.cpp
    theme.h
    touch_surface_adapter.cpp
    touch_surface_adapter.h
    touch_surface.qrc
    "${CONTINUITY_I18N_QRC}"
)

target_link_libraries(synapse-continuity-touch PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Qml
    Qt6::Quick
    Qt6::QuickControls2
)

if(UNIX AND NOT APPLE)
    target_compile_options(synapse-continuity-touch PRIVATE
        -Wall -Wextra -Wpedantic -Werror -fstack-protector-strong -fPIC
        $<$<CXX_COMPILER_ID:Clang>:-Wno-c++26-extensions>)
    target_link_options(synapse-continuity-touch PRIVATE -Wl,-z,relro,-z,now -pie)
elseif(WIN32)
    target_link_libraries(synapse-continuity-touch PRIVATE user32)
    set_target_properties(synapse-continuity-touch PROPERTIES WIN32_EXECUTABLE TRUE)
elseif(APPLE)
    set_target_properties(synapse-continuity-touch PROPERTIES MACOSX_BUNDLE TRUE)
endif()

include(GNUInstallDirs)
install(TARGETS synapse-continuity-touch RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES plugin.json DESTINATION ${CMAKE_INSTALL_DATADIR}/synapse/plugins/synapse-continuity-touch)
install(FILES ${CONTINUITY_QM_FILES} DESTINATION ${CMAKE_INSTALL_DATADIR}/synapse-continuity/i18n)
