# SPDX-License-Identifier: MIT
# Unified Cross-Platform CMake Build for Synapse Continuity
# Targets:
#   - Universal Linux (Wayland / X11 / GNOME / KDE / AppImage)
#   - Windows 10 / 11 (x86_64 & ARM64: CLI + SYC4 Daemon + Win32 GUI + optional Qt6 QML GUI)
#   - macOS 13+ (Universal / Apple Silicon / Intel: CLI + SYC4 Daemon + Cocoa Adapter + Qt6 .app)
cmake_minimum_required(VERSION 3.24)

if(APPLE)
    project(synapse_continuity VERSION 0.1.0 LANGUAGES C OBJC)
else()
    project(synapse_continuity VERSION 0.1.0 LANGUAGES C)
endif()

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

option(SYNAPSE_USE_OPENSSL "Use OpenSSL libcrypto when available (OFF forces builtin RFC C17 crypto)" ON)
option(SYNAPSE_BUILD_QT_GUI "Build Qt6 QML graphical surface host when Qt6 is available" ON)
option(SYNAPSE_BUILD_TESTS "Enable CTest crypto and SYC4 selftest suite" ON)

set(SC_COMMON_SOURCES
    src/capability_registry.c
    src/pairing_grants.c
    src/activity_handoff_v2.c
    src/file_stream_v2.c
    src/clipboard_sync_v2.c
    src/input_topology_v2.c
    src/agent_automation_v1.c
    src/cross_platform/sc_crypto.c
    src/cross_platform/sc_json.c
    src/cross_platform/sc_platform.c
    src/cross_platform/sc_wire.c
)

set(SC_CRYPTO_LIBS "")
set(SC_CRYPTO_DEFS "")

if(SYNAPSE_USE_OPENSSL AND NOT MINGW)
    find_package(OpenSSL QUIET)
    if(OpenSSL_FOUND)
        message(STATUS "Synapse Continuity: using OpenSSL::Crypto (${OPENSSL_VERSION})")
        list(APPEND SC_CRYPTO_LIBS OpenSSL::Crypto)
        list(APPEND SC_CRYPTO_DEFS SC_USE_OPENSSL=1)
    else()
        message(STATUS "Synapse Continuity: OpenSSL not found; using built-in RFC C17 crypto")
    endif()
else()
    message(STATUS "Synapse Continuity: using zero-DLL built-in RFC C17 crypto")
endif()

set(SC_OS_LIBS "")
if(WIN32)
    list(APPEND SC_OS_LIBS ws2_32 bcrypt advapi32 shell32 user32)
endif()

add_library(synapse_continuity_portable STATIC ${SC_COMMON_SOURCES})
target_include_directories(synapse_continuity_portable PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/cross_platform"
)
target_compile_definitions(synapse_continuity_portable PUBLIC ${SC_CRYPTO_DEFS})
target_link_libraries(synapse_continuity_portable PUBLIC ${SC_CRYPTO_LIBS} ${SC_OS_LIBS})

if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(synapse_continuity_portable PRIVATE -Wall -Wextra -Werror)
endif()

# 1. Cross-Platform CLI & JSON Contract Host (synapse-continuity / synapse-continuity.exe)
add_executable(synapse-continuity src/cross_platform/sc_cli_main.c)
target_link_libraries(synapse-continuity PRIVATE synapse_continuity_portable)

# 2. Cross-Platform SYC4 Encrypted Peer Daemon (synapse-continuityd / synapse-continuityd.exe)
add_executable(synapse-continuityd src/cross_platform/sc_daemon_main.c)
target_link_libraries(synapse-continuityd PRIVATE synapse_continuity_portable)

if(UNIX AND NOT APPLE)
    set(_SC_ARCH_CFLAGS "")
    set(_SC_ARCH_LDFLAGS "")
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
        set(_SC_ARCH_CFLAGS -march=armv8-a -mtune=generic -mbranch-protection=standard)
        set(_SC_ARCH_LDFLAGS -Wl,-z,max-page-size=65536 -Wl,-z,force-bti)
    endif()
    foreach(tgt IN ITEMS synapse_continuity_portable synapse-continuity synapse-continuityd)
        target_compile_options(${tgt} PRIVATE -fstack-protector-strong ${_SC_ARCH_CFLAGS})
    endforeach()
    target_link_options(synapse-continuity PRIVATE -Wl,-z,relro,-z,now -pie ${_SC_ARCH_LDFLAGS})
    target_link_options(synapse-continuityd PRIVATE -Wl,-z,relro,-z,now -pie ${_SC_ARCH_LDFLAGS})
endif()

if(MINGW)
    # Link MinGW runtime statically so Windows .exe binaries require zero third-party DLLs
    set(_SC_MINGW_STATIC_FLAGS -static)
    if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        list(APPEND _SC_MINGW_STATIC_FLAGS -static-libgcc)
    endif()
    foreach(tgt IN ITEMS synapse-continuity synapse-continuityd)
        target_link_options(${tgt} PRIVATE ${_SC_MINGW_STATIC_FLAGS})
    endforeach()
endif()

# 3. Native OS Auxiliary Display Adapters, Zero-DLL Windows GUI & User-Scope Uninstaller
if(WIN32)
    add_library(synapse_touch_adapter_win32 STATIC
        adapters/windows/touch_adapter_win32.c
    )
    target_include_directories(synapse_touch_adapter_win32 PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(synapse_touch_adapter_win32 PUBLIC dxva2 user32)

    add_executable(synapse-continuity-gui WIN32
        adapters/windows/continuity_gui_win32.c
        adapters/windows/continuity_gui.rc
    )
    target_link_libraries(synapse-continuity-gui PRIVATE
        synapse_continuity_portable
        advapi32
        comdlg32
        dwmapi
        gdi32
        shell32
        user32
        ws2_32
    )

    add_executable(synapse-continuity-uninstall WIN32
        adapters/windows/continuity_uninstall_win32.c
        adapters/windows/continuity_uninstall.rc
    )
    target_link_libraries(synapse-continuity-uninstall PRIVATE
        advapi32
        gdi32
        ole32
        shell32
        user32
        uuid
    )

    if(MINGW)
        target_link_options(synapse-continuity-gui PRIVATE -municode ${_SC_MINGW_STATIC_FLAGS})
        target_link_options(synapse-continuity-uninstall PRIVATE -municode ${_SC_MINGW_STATIC_FLAGS})
    endif()
elseif(APPLE)
    add_library(synapse_touch_adapter_macos STATIC
        adapters/macos/touch_adapter_macos.m
    )
    target_include_directories(synapse_touch_adapter_macos PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(synapse_touch_adapter_macos PUBLIC
        "-framework CoreGraphics"
        "-framework AppKit"
        "-framework ApplicationServices"
    )
endif()

# 4. Qt6 QML Graphical Surface Host (Linux / Windows / macOS with 64 pinned locales)
if(SYNAPSE_BUILD_QT_GUI AND NOT CMAKE_CROSSCOMPILING)
    enable_language(CXX)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    find_package(Qt6 QUIET COMPONENTS Core Gui Qml Quick QuickControls2 LinguistTools)
    if(Qt6_FOUND)
        message(STATUS "Synapse Continuity: building Qt6 QML graphical host (64 locales)")
        add_subdirectory(gui)
    else()
        message(STATUS "Synapse Continuity: Qt6 not found; building CLI/daemon targets only")
    endif()
endif()

include(GNUInstallDirs)
install(TARGETS synapse-continuity synapse-continuityd RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(TARGET synapse-continuity-gui)
    install(TARGETS synapse-continuity-gui RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()
if(TARGET synapse-continuity-uninstall)
    install(TARGETS synapse-continuity-uninstall RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

if(SYNAPSE_BUILD_TESTS)
    enable_testing()
    add_test(NAME sc_crypto_selftest COMMAND synapse-continuity selftest --format json)
endif()

set(CPACK_PACKAGE_NAME "SynapseContinuity")
set(CPACK_PACKAGE_VENDOR "Synapse")
set(CPACK_PACKAGE_VERSION "0.1.0-alpha.2")
if(WIN32)
    set(CPACK_GENERATOR "ZIP")
elseif(APPLE)
    set(CPACK_GENERATOR "TGZ")
else()
    set(CPACK_GENERATOR "TGZ")
endif()
include(CPack)
