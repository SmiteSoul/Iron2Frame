#if defined(__EMSCRIPTEN__)

#include <emscripten/emscripten.h>

#include <cstdio>

#include "engine/platform/platform.hpp"

namespace engine::platform {
namespace {

bool g_initialized = false;

} // namespace

bool initialize() noexcept {
    g_initialized = true;
    return true;
}

void shutdown() noexcept {
    g_initialized = false;
}

bool is_initialized() noexcept {
    return g_initialized;
}

std::uint64_t get_monotonic_time_ns() noexcept {
    // emscripten_get_now() returns a monotonic timestamp in milliseconds (double).
    const double ms = emscripten_get_now();
    if (ms <= 0.0) {
        return 0;
    }
    return static_cast<std::uint64_t>(ms * 1000000.0);
}

void sleep_milliseconds(std::uint32_t /*milliseconds*/) noexcept {
    // Blocking sleep is forbidden on the browser main thread.
    // Future WebAssembly entry points should drive ApplicationLoop::run_frame()
    // through emscripten_set_main_loop_arg().
}

void write_console(std::string_view text, bool is_error) noexcept {
    if (text.empty()) {
        return;
    }
    std::FILE* stream = is_error ? stderr : stdout;
    std::fwrite(text.data(), 1, text.size(), stream);
    std::fflush(stream);
}

std::size_t get_process_memory_bytes() noexcept {
    // Portable process RSS is not exposed in the standard WebAssembly environment.
    return 0;
}

const char* get_backend_name() noexcept {
    return "Emscripten (WebAssembly)";
}

} // namespace engine::platform

#endif // defined(__EMSCRIPTEN__)
