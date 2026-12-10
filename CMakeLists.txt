cmake_minimum_required(VERSION 3.20)
project(EXBER CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT WIN32)
    message(FATAL_ERROR "Windows only.")
endif()

add_compile_definitions(_WIN32_WINNT=0x0A00 WINVER=0x0A00 NOMINMAX)

# ── Vendored Luau 749 compiler (MIT, source only) ────────────────────────────
# Pinned to luau-lang/luau 5d0e79e ("Sync to upstream/release/749") so the
# bytecode version matches the client. Added before our warning flags so the
# upward tree builds with its own settings.
set(LUAU_BUILD_CLI OFF CACHE BOOL "" FORCE)
set(LUAU_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(LUAU_BUILD_WEB OFF CACHE BOOL "" FORCE)
set(LUAU_WERROR OFF CACHE BOOL "" FORCE)
add_subdirectory(vendor/luau EXCLUDE_FROM_ALL)

# The upstream tree is written against C++17; keep it there instead of the
# project-wide C++20.
set_target_properties(
    Luau.Common Luau.Ast Luau.Bytecode Luau.Compiler Luau.VM Luau.Inliner
    Luau.Config Luau.Analysis Luau.CodeGen Luau.Require Luau.CLI.lib isocline
    PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON
)

if(MSVC)
    add_compile_options(/W4 /MP /Ox /GS- /EHsc /wd4100 /wd4201 /wd4996)
    enable_language(RC)
endif()

# ── External core (level 3: no injection, no DLL) ─────────────────────────────
add_library(exber_core STATIC
    rbx/process.cpp
    rbx/memory.cpp
    rbx/pattern.cpp
    rbx/offsets.cpp
    rbx/instance.cpp
    rbx/datamodel.cpp
    rbx/bytecode.cpp
    rbx/script.cpp
    rbx/executor.cpp
)
target_include_directories(exber_core PUBLIC include)
target_link_libraries(exber_core PUBLIC kernel32 psapi version Luau.Compiler)

# ── Probe (attach diagnostics, console) ──────────────────────────────────────
add_executable(exber_probe tools/probe.cpp)
target_link_libraries(exber_probe PRIVATE exber_core user32)

# ── Hook injector (maps this exe into the client, loads ../Roblox.dll) ───────
add_executable(exber_hookinject tools/hookinject/injector.cpp)
target_link_libraries(exber_hookinject PRIVATE kernel32 user32)

# ── Injector (legacy, kept for reference) ────────────────────────────────────
add_executable(exber_injector
    injector/main.cpp
    injector/injector.cpp
    injector/process.cpp
)
target_include_directories(exber_injector PRIVATE include)
target_link_libraries(exber_injector PRIVATE kernel32 user32 advapi32 psapi ntdll)

# ── Payload DLL ───────────────────────────────────────────────────────────────
add_library(exber_payload SHARED
    payload/dllmain.cpp
    payload/luau/scanner.cpp
    payload/luau/vm_hooks.cpp
    payload/unc/unc.cpp
    payload/ipc/pipe_server.cpp
)
target_include_directories(exber_payload PRIVATE include)
target_link_libraries(exber_payload PRIVATE kernel32 user32 advapi32 wininet psapi)

# ── WebView2 SDK (host only) ──────────────────────────────────────────────────
set(WEBVIEW2_VERSION "1.0.4370.26")
set(WEBVIEW2_DIR "${CMAKE_BINARY_DIR}/webview2-sdk")
set(WEBVIEW2_HEADER "${WEBVIEW2_DIR}/build/native/include/WebView2.h")

if(NOT EXISTS "${WEBVIEW2_HEADER}")
    set(WEBVIEW2_NUPKG "${CMAKE_BINARY_DIR}/microsoft.web.webview2.${WEBVIEW2_VERSION}.nupkg")
    message(STATUS "Downloading WebView2 SDK ${WEBVIEW2_VERSION}")
    file(DOWNLOAD
        "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/${WEBVIEW2_VERSION}/microsoft.web.webview2.${WEBVIEW2_VERSION}.nupkg"
        "${WEBVIEW2_NUPKG}"
        STATUS WEBVIEW2_DOWNLOAD_STATUS
        TLS_VERIFY ON
        TIMEOUT 180
    )
    list(GET WEBVIEW2_DOWNLOAD_STATUS 0 WEBVIEW2_DOWNLOAD_CODE)
    if(NOT WEBVIEW2_DOWNLOAD_CODE EQUAL 0)
        list(GET WEBVIEW2_DOWNLOAD_STATUS 1 WEBVIEW2_DOWNLOAD_TEXT)
        message(FATAL_ERROR "WebView2 SDK download failed: ${WEBVIEW2_DOWNLOAD_TEXT}")
    endif()
    file(ARCHIVE_EXTRACT INPUT "${WEBVIEW2_NUPKG}" DESTINATION "${WEBVIEW2_DIR}")
endif()

if(NOT EXISTS "${WEBVIEW2_HEADER}")
    message(FATAL_ERROR "WebView2 SDK extraction failed: ${WEBVIEW2_HEADER} missing")
endif()

# ── Desktop host (Win32 + WebView2) ───────────────────────────────────────────
set(EXBER_UI_HTML "")
file(GLOB EXBER_UI_HTML_CANDIDATES "${CMAKE_SOURCE_DIR}/EXBER*Script Hub UI.html")
if(EXBER_UI_HTML_CANDIDATES)
    list(GET EXBER_UI_HTML_CANDIDATES 0 EXBER_UI_HTML)
endif()

add_executable(exber_host WIN32
    host/main.cpp
    host/exber.rc
    bridge/bridge.cpp
)
target_include_directories(exber_host PRIVATE
    include
    "${WEBVIEW2_DIR}/build/native/include"
)
target_link_libraries(exber_host PRIVATE
    exber_core
    "${WEBVIEW2_DIR}/build/native/x64/WebView2LoaderStatic.lib"
    kernel32 user32 advapi32 psapi ntdll shell32 shlwapi ole32 oleaut32 version dwmapi winhttp
)

if(EXISTS "${CMAKE_SOURCE_DIR}/offsets.json")
    add_custom_command(TARGET exber_host POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy
            "${CMAKE_SOURCE_DIR}/offsets.json"
            "$<TARGET_FILE_DIR:exber_host>/offsets.json"
        COMMENT "Copying offsets.json into host output folder"
    )
    add_custom_command(TARGET exber_probe POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy
            "${CMAKE_SOURCE_DIR}/offsets.json"
            "$<TARGET_FILE_DIR:exber_probe>/offsets.json"
        COMMENT "Copying offsets.json into probe output folder"
    )
endif()

if(EXISTS "${CMAKE_SOURCE_DIR}/bridge.example.json")
    add_custom_command(TARGET exber_host POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy
            "${CMAKE_SOURCE_DIR}/bridge.example.json"
            "$<TARGET_FILE_DIR:exber_host>/bridge.example.json"
        COMMENT "Copying bridge.example.json into host output folder"
    )
endif()

if(EXBER_UI_HTML)
    add_custom_command(TARGET exber_host POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy
            "${EXBER_UI_HTML}"
            "$<TARGET_FILE_DIR:exber_host>/ui.html"
        COMMENT "Copying EXBER UI into host output folder"
    )
else()
    message(WARNING "EXBER UI html not found; exber_host will start without ui.html")
endif()

if(EXISTS "${CMAKE_SOURCE_DIR}/assets")
    add_custom_command(TARGET exber_host POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${CMAKE_SOURCE_DIR}/assets"
            "$<TARGET_FILE_DIR:exber_host>/assets"
        COMMENT "Copying UI assets into host output folder"
    )
endif()

set_target_properties(exber_injector exber_payload exber_host exber_probe exber_hookinject PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/build"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/build"
)
