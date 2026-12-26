#include <cstdio>

#include "tests/test_harness.hpp"

namespace engine::tests {

void test_error_helpers(TestContext& ctx);
void test_engine_lifecycle_init_and_shutdown(TestContext& ctx);
void test_platform_detection_and_primitives(TestContext& ctx);
void test_memory_tracking_and_budget(TestContext& ctx);
void test_logging_levels_and_file_output(TestContext& ctx);
void test_configuration_defaults_validation_and_roundtrip(TestContext& ctx);
void test_clock_and_application_loop(TestContext& ctx);
void test_graphics_camera_spritesheet_and_packing(TestContext& ctx);
void test_world_generation_stages_and_determinism(TestContext& ctx);
void test_simulation_clock_events_and_determinism(TestContext& ctx);
void test_economy_production_integrity_and_determinism(TestContext& ctx);
void test_geo_system_and_integrity(TestContext& ctx);
void test_military_system_all_requirements(TestContext& ctx);
void test_amphibious_transport_and_landing(TestContext& ctx);
void test_naval_navigation_strict_maritime(TestContext& ctx);
void test_movement_supremacy_anti_p2w(TestContext& ctx);
void test_ai_doctrine_diplomacy_and_fog_of_war(TestContext& ctx);
void test_ai_twelve_strategic_scenarios(TestContext& ctx);

} // namespace engine::tests

int main() {
    const engine::tests::TestEntry suite[] = {
        {"core.error_helpers", engine::tests::test_error_helpers},
        {"core.lifecycle_init_and_shutdown", engine::tests::test_engine_lifecycle_init_and_shutdown},
        {"platform.detection_and_primitives", engine::tests::test_platform_detection_and_primitives},
        {"memory.tracking_and_budget", engine::tests::test_memory_tracking_and_budget},
        {"logging.levels_and_file_output", engine::tests::test_logging_levels_and_file_output},
        {"configuration.defaults_validation_and_roundtrip", engine::tests::test_configuration_defaults_validation_and_roundtrip},
        {"time_and_loop.clock_and_application_loop", engine::tests::test_clock_and_application_loop},
        {"graphics.camera_spritesheet_and_packing", engine::tests::test_graphics_camera_spritesheet_and_packing},
        {"world.generation_stages_and_determinism", engine::tests::test_world_generation_stages_and_determinism},
        {"simulation.clock_events_and_determinism", engine::tests::test_simulation_clock_events_and_determinism},
        {"economy.production_integrity_and_determinism", engine::tests::test_economy_production_integrity_and_determinism},
        {"geo.real_world_integrity_and_projection", engine::tests::test_geo_system_and_integrity},
        {"military.units_movement_combat_and_determinism", engine::tests::test_military_system_all_requirements},
        {"military.amphibious_transport_and_landing", engine::tests::test_amphibious_transport_and_landing},
        {"military.naval_navigation_strict_maritime", engine::tests::test_naval_navigation_strict_maritime},
        {"military.movement_supremacy_anti_p2w", engine::tests::test_movement_supremacy_anti_p2w},
        {"ai.doctrine_diplomacy_and_fog_of_war", engine::tests::test_ai_doctrine_diplomacy_and_fog_of_war},
        {"ai.twelve_strategic_scenarios", engine::tests::test_ai_twelve_strategic_scenarios},
    };

    int total_checks = 0;
    int total_failures = 0;
    int passed_tests = 0;
    constexpr int total_tests = static_cast<int>(sizeof(suite) / sizeof(suite[0]));

    std::printf("Running %d engine foundation tests...\n", total_tests);

    for (const engine::tests::TestEntry& entry : suite) {
        engine::tests::TestContext ctx = {};
        ctx.current_test = entry.name;
        entry.fn(ctx);

        total_checks += ctx.checks_run;
        total_failures += ctx.checks_failed;

        if (ctx.checks_failed == 0) {
            ++passed_tests;
            std::printf("  [PASS] %s (%d checks)\n", entry.name, ctx.checks_run);
        } else {
            std::printf("  [FAIL] %s (%d/%d checks failed)\n",
                        entry.name, ctx.checks_failed, ctx.checks_run);
        }
    }

    std::printf("Summary: %d/%d tests passed, %d checks run, %d failed.\n",
                passed_tests, total_tests, total_checks, total_failures);
    return (total_failures == 0) ? 0 : 1;
}
