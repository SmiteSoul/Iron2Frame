cmake_minimum_required(VERSION 3.16)

project(engine_foundation LANGUAGES CXX)

# Strict C++17 without compiler-specific extensions.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ENGINE_BUILD_TESTS "Build the engine foundation unit tests" ON)
option(ENGINE_BUILD_SDL_APP "Build the SDL2 graphical target (iron_front)" ON)
option(ENGINE_STATIC_RUNTIME "Link the C/C++ runtime statically on Windows to simplify Win7 deployment" ON)
option(ENGINE_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
set(ENGINE_ENABLE_VERBOSE_LOGS "AUTO" CACHE STRING "Enable TRACE/DEBUG logs (AUTO, ON, OFF)")
set_property(CACHE ENGINE_ENABLE_VERBOSE_LOGS PROPERTY STRINGS AUTO ON OFF)

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/compiler-options.cmake)

# Select exactly one OS backend at configure time.
if(EMSCRIPTEN)
    set(ENGINE_PLATFORM_SOURCE engine/platform/platform_emscripten.cpp)
    set(ENGINE_PLATFORM_LABEL "Emscripten / WebAssembly")
elseif(WIN32)
    set(ENGINE_PLATFORM_SOURCE engine/platform/platform_win32.cpp)
    set(ENGINE_PLATFORM_LABEL "Win32 (Windows 7 SP1 target)")
else()
    set(ENGINE_PLATFORM_SOURCE engine/platform/platform_posix.cpp)
    set(ENGINE_PLATFORM_LABEL "POSIX (Linux development backend)")
endif()

message(STATUS "Engine platform backend: ${ENGINE_PLATFORM_LABEL}")

add_library(engine_core STATIC
    engine/core/error.cpp
    engine/core/lifecycle.cpp
    engine/core/engine_context.cpp
    ${ENGINE_PLATFORM_SOURCE}
    engine/memory/memory_tracker.cpp
    engine/logging/logger.cpp
    engine/configuration/config.cpp
    engine/time/clock.cpp
    engine/runtime/app_loop.cpp
)

target_include_directories(engine_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
engine_apply_compiler_options(engine_core)

if(ENGINE_ENABLE_VERBOSE_LOGS STREQUAL "ON")
    target_compile_definitions(engine_core PUBLIC ENGINE_ENABLE_VERBOSE_LOGS=1)
elseif(ENGINE_ENABLE_VERBOSE_LOGS STREQUAL "OFF")
    target_compile_definitions(engine_core PUBLIC ENGINE_ENABLE_VERBOSE_LOGS=0)
endif()

if(WIN32 AND NOT EMSCRIPTEN)
    # Lock API surface strictly to Windows 7 SP1 (0x0601).
    target_compile_definitions(engine_core PUBLIC
        _WIN32_WINNT=0x0601
        WINVER=0x0601
        PSAPI_VERSION=1
        WIN32_LEAN_AND_MEAN
        NOMINMAX
    )
    # psapi provides GetProcessMemoryInfo on Windows 7 SP1.
    target_link_libraries(engine_core PUBLIC psapi)
endif()

# Minimal native foundation executable (produces engine_app.exe on Windows).
add_executable(engine_app
    engine/runtime/main.cpp
)
target_link_libraries(engine_app PRIVATE engine_core)
engine_apply_compiler_options(engine_app)

if(EMSCRIPTEN)
    # Single-threaded is the default in Emscripten when -pthread is not enabled.
    target_link_options(engine_app PRIVATE
        "-sENVIRONMENT=web"
    )
endif()

# Graphical C++17 + SDL2 target (produces iron_front.js + iron_front.wasm on Emscripten,
# or iron_front.exe natively on Windows x86 when SDL2 is available).
if(ENGINE_BUILD_SDL_APP)
    add_executable(iron_front
        engine/graphics/camera2d.cpp
        engine/graphics/resource_manager.cpp
        engine/graphics/texture_atlas.cpp
        engine/graphics/pixel_renderer.cpp
        engine/graphics/test_sprites.cpp
        engine/world/rng_noise.cpp
        engine/world/world_generator.cpp
        engine/runtime/iron_front_main.cpp
    )
    target_link_libraries(iron_front PRIVATE engine_core)
    engine_apply_compiler_options(iron_front)

    if(EMSCRIPTEN)
        target_compile_options(iron_front PRIVATE "-sUSE_SDL=2")
        target_link_options(iron_front PRIVATE
            "-sUSE_SDL=2"
            "-sINITIAL_MEMORY=16777216"
            "-sALLOW_MEMORY_GROWTH=1"
            "-sMAXIMUM_MEMORY=268435456"
            "-sENVIRONMENT=web"
        )
        set_target_properties(iron_front PROPERTIES SUFFIX ".js")
    else()
        find_package(SDL2 REQUIRED)
        target_link_libraries(iron_front PRIVATE SDL2::SDL2)
        if(TARGET SDL2::SDL2main)
            target_link_libraries(iron_front PRIVATE SDL2::SDL2main)
        endif()
    endif()
endif()

if(ENGINE_BUILD_TESTS)
    add_executable(engine_tests
        engine/graphics/camera2d.cpp
        engine/world/rng_noise.cpp
        engine/world/world_generator.cpp
        tests/test_main.cpp
        tests/test_core.cpp
        tests/test_platform.cpp
        tests/test_memory.cpp
        tests/test_logging.cpp
        tests/test_configuration.cpp
        tests/test_time_and_loop.cpp
        tests/test_graphics.cpp
        tests/test_world.cpp
    )
    target_link_libraries(engine_tests PRIVATE engine_core)
    engine_apply_compiler_options(engine_tests)

    add_executable(world_eval
        engine/world/rng_noise.cpp
        engine/world/world_generator.cpp
        tests/world_eval.cpp
    )
    target_link_libraries(world_eval PRIVATE engine_core)
    engine_apply_compiler_options(world_eval)

    enable_testing()
    if(NOT CMAKE_CROSSCOMPILING)
        add_test(NAME engine_tests COMMAND engine_tests)
    endif()
endif()
