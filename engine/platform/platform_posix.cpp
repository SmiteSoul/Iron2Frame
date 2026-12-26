#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)

#include <time.h>
#include <unistd.h>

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
    struct timespec ts = {};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    if (ts.tv_sec < 0 || ts.tv_nsec < 0) {
        return 0;
    }
    return static_cast<std::uint64_t>(ts.tv_sec) * 1000000000ULL +
           static_cast<std::uint64_t>(ts.tv_nsec);
}

void sleep_milliseconds(std::uint32_t milliseconds) noexcept {
    if (milliseconds == 0) {
        return;
    }
    struct timespec req = {};
    req.tv_sec = static_cast<time_t>(milliseconds / 1000U);
    req.tv_nsec = static_cast<long>((milliseconds % 1000U) * 1000000UL);
    struct timespec rem = {};
    while (nanosleep(&req, &rem) == -1) {
        // Retry if interrupted by a signal (EINTR).
        req = rem;
        if (req.tv_sec == 0 && req.tv_nsec == 0) {
            break;
        }
    }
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
#if defined(__linux__)
    std::FILE* file = std::fopen("/proc/self/statm", "r");
    if (file == nullptr) {
        return 0;
    }
    unsigned long long size_pages = 0;
    unsigned long long resident_pages = 0;
    const int parsed = std::fscanf(file, "%llu %llu", &size_pages, &resident_pages);
    std::fclose(file);
    if (parsed != 2) {
        return 0;
    }
    const long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) {
        return 0;
    }
    return static_cast<std::size_t>(resident_pages) * static_cast<std::size_t>(page_size);
#else
    return 0;
#endif
}

const char* get_backend_name() noexcept {
#if defined(__linux__)
    return "POSIX (Linux development backend)";
#else
    return "POSIX (generic)";
#endif
}

} // namespace engine::platform

#endif // !defined(_WIN32) && !defined(__EMSCRIPTEN__)
