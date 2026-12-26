#include <cstdio>

#include "engine/platform/platform.hpp"
#include "engine/world/world_generator.hpp"

int main() {
    engine::platform::initialize();

    static constexpr std::uint64_t kSeeds[5] = {1001ULL, 2024ULL, 4217ULL, 7789ULL, 9103ULL};
    static constexpr const char* kNationCodes = "AVDSOM";

    engine::world::GenerationParams params = {};
    params.width = 560;
    params.height = 280;
    params.target_provinces = 40;

    std::printf("Evaluating 5 procedural world seeds (%dx%d, target=%d provinces)...\n\n",
                params.width, params.height, params.target_provinces);

    for (std::uint64_t seed : kSeeds) {
        params.seed = seed;
        engine::world::WorldMap world;
        const engine::core::Error err = engine::world::generate_world(params, world);
        if (err) {
            std::printf("SEED %llu FAILED: %s\n",
                        static_cast<unsigned long long>(seed), err.message);
            continue;
        }

        const auto& r = world.report;
        std::printf(
            "Seed %llu | valid=%s | time=%.2f ms | prov=%d | masses=%d | land=%.1f%%\n"
            "  Area min=%u max=%u mean=%.0f max/min=%.2fx stddev/mean=%.2f\n"
            "  Disc prov=%d nat=%d | empty prov=%d nat=%d | coast=%u provB=%u natB=%u\n"
            "  Nations: Albion=%d Varenia=%d Dravik=%d Solmark=%d Ostland=%d Meridia=%d\n",
            static_cast<unsigned long long>(seed),
            r.valid ? "YES" : "NO",
            static_cast<double>(r.generation_time_us) / 1000.0,
            r.province_count,
            r.landmass_count,
            static_cast<double>(r.land_ratio) * 100.0,
            r.min_province_area,
            r.max_province_area,
            static_cast<double>(r.mean_province_area),
            static_cast<double>(r.area_max_to_min_ratio),
            static_cast<double>(r.area_stddev_ratio),
            r.disconnected_provinces,
            r.disconnected_nations,
            r.empty_provinces,
            r.empty_nations,
            r.coastline_pixels,
            r.provincial_border_pixels,
            r.national_border_pixels,
            r.provinces_per_nation[0],
            r.provinces_per_nation[1],
            r.provinces_per_nation[2],
            r.provinces_per_nation[3],
            r.provinces_per_nation[4],
            r.provinces_per_nation[5]);

        // Compact ASCII overview (70x18) to quickly verify silhouette & nation coherence.
        for (int y = 0; y < world.height; y += 16) {
            std::printf("  ");
            for (int x = 0; x < world.width; x += 8) {
                const std::uint8_t nid = world.nation_at(x, y);
                std::putchar((nid < 6) ? kNationCodes[nid] : '.');
            }
            std::putchar('\n');
        }
        std::putchar('\n');
    }

    engine::platform::shutdown();
    return 0;
}
