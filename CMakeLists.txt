cmake_minimum_required(VERSION 3.20)
project(EXBER CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT WIN32)
    message(FATAL_ERROR "Windows only.")
endif()

if(MSVC)
    add_compile_options(/W4 /MP /Ox /GS- /EHsc /wd4100 /wd4201 /wd4996)
endif()

# ── Injector ──────────────────────────────────────────────────────────────────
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

set_target_properties(exber_injector exber_payload PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/build"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/build"
)
