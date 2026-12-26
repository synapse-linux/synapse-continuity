# SPDX-License-Identifier: MIT
# Cross-platform CMake build for Synapse Continuity Touch Auxiliary Surface
# Supports Linux (Wayland/X11), Windows (10/11 WS_EX_NOACTIVATE), and macOS (NSPanel).
cmake_minimum_required(VERSION 3.24)
project(synapse_continuity_touch VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

find_package(Qt6 REQUIRED COMPONENTS Core Gui Qml Quick QuickControls2)

add_executable(synapse-continuity-touch
    main.cpp
    touch_surface_adapter.cpp
    touch_surface_adapter.h
    touch_surface.qrc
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
        -Wall -Wextra -Wpedantic -Werror -fstack-protector-strong -fPIC)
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
