#include "tests/test_harness.hpp"

#include "engine/economy/economy_system.hpp"
#include "engine/platform/platform.hpp"
#include "engine/simulation/simulation_manager.hpp"
#include "engine/world/world_generator.hpp"

namespace engine::tests {

void test_economy_production_integrity_and_determinism(TestContext& ctx) {
    using namespace engine::economy;
    using namespace engine::simulation;

    CHECK(ctx, platform::initialize());

    // Generar un mapa real determinista pequeño para las pruebas económicas.
    world::GenerationParams wparams = {};
    wparams.seed = 1001ULL;
    wparams.width = 280;
    wparams.height = 140;
    wparams.target_provinces = 40;
    wparams.min_island_pixels = 80;
    wparams.min_lake_pixels = 70;
    wparams.border_warp_strength = 8.0f;
    wparams.border_warp_frequency = 0.06f;

    world::WorldMap map;
    CHECK(ctx, world::generate_world(wparams, map).is_ok());

    // Verificar rechazo de mundo vacío.
    world::WorldMap empty_map;
    SimulationManager sim_empty;
    EconomySystem econ_empty;
    CHECK(ctx, !econ_empty.initialize(empty_map, sim_empty).is_ok());
    CHECK_EQ(ctx, econ_empty.diagnostics().validation_errors, static_cast<std::uint64_t>(1));

    // Inicializar simulación y sistema económico.
    SimulationManager sim;
    SimulationConfig scfg = {};
    scfg.rng_seed = 19001918ULL;
    scfg.start_paused = true;
    scfg.enable_calendar_markers = false;
    sim.initialize(scfg);

    EconomyConfig ecfg = {};
    ecfg.max_stock_cap = 50000; // Tope bajo para probar también prevención de desbordamiento
    EconomySystem econ;
    CHECK(ctx, econ.initialize(map, sim, ecfg).is_ok());
    CHECK_EQ(ctx, econ.nation_count(), static_cast<std::size_t>(6));
    CHECK_EQ(ctx, econ.diagnostics().cycles_processed, static_cast<std::uint64_t>(0));

    // 1. Verificar que la producción nacional coincide exactamente con la suma provincial.
    for (std::size_t n = 0; n < econ.nation_count(); ++n) {
        const NationalEconomy* ne = econ.nation_economy(static_cast<std::uint8_t>(n));
        CHECK(ctx, ne != nullptr);
        std::int64_t sum_prod[kResourceCount] = {};
        std::int64_t sum_tax = 0;
        std::uint16_t prov_count = 0;

        for (std::size_t p = 0; p < map.provinces.size(); ++p) {
            const ProvinceEconomy* pe = econ.province_economy(static_cast<std::uint16_t>(p));
            CHECK(ctx, pe != nullptr);
            if (pe->nation_id == static_cast<std::uint8_t>(n)) {
                ++prov_count;
                sum_tax += pe->tax_income;
                if (pe->primary_resource != ResourceId::Money) {
                    sum_prod[static_cast<std::size_t>(pe->primary_resource)] += pe->effective_production;
                }
            }
        }

        CHECK_EQ(ctx, ne->province_count, prov_count);
        CHECK_EQ(ctx, ne->income, sum_tax);
        CHECK_EQ(ctx, ne->expenses, ecfg.base_admin_expense_per_province * static_cast<std::int64_t>(prov_count));
        CHECK_EQ(ctx, ne->balance, ne->income - ne->expenses);
        for (std::size_t r = 0; r < static_cast<std::size_t>(ResourceId::Money); ++r) {
            CHECK_EQ(ctx, ne->resources[r].production, sum_prod[r]);
            CHECK_EQ(ctx, ne->resources[r].consumption,
                     ecfg.base_consumption_per_province[r] * static_cast<std::int64_t>(prov_count));
        }
    }

    // 2. Verificar integración con pausa del reloj: no aplica ciclos en pausa.
    const std::uint64_t chk_initial = econ.compute_checksum();
    CHECK_EQ(ctx, sim.update(5.0), static_cast<std::uint64_t>(0));
    CHECK_EQ(ctx, econ.diagnostics().cycles_processed, static_cast<std::uint64_t>(0));
    CHECK_EQ(ctx, econ.compute_checksum(), chk_initial);

    // 3. Avanzar exactamente 1 día y comprobar reservas, ingresos, gastos e historial.
    const NationalEconomy nat0_before = *econ.nation_economy(0);
    sim.step_one_day();
    CHECK_EQ(ctx, econ.diagnostics().cycles_processed, static_cast<std::uint64_t>(1));

    const NationalEconomy* nat0_after = econ.nation_economy(0);
    CHECK(ctx, nat0_after != nullptr);
    const std::int64_t expected_food =
        nat0_before.resources[0].stock + nat0_before.resources[0].production - nat0_before.resources[0].consumption;
    const std::int64_t expected_money =
        nat0_before.resources[5].stock + nat0_before.income - nat0_before.expenses;
    CHECK_EQ(ctx, nat0_after->resources[0].stock, expected_food);
    CHECK_EQ(ctx, nat0_after->resources[5].stock, expected_money);
    CHECK_EQ(ctx, nat0_after->history_count, static_cast<std::size_t>(1));
    CHECK(ctx, econ.transaction_log_count() > 0U);

    // 4. Antiduplicación estricta: reinyectar un evento con el ciclo ya aplicado no altera reservas.
    const std::uint64_t chk_before_dup = econ.compute_checksum();
    SimulationEvent dup_ev = {};
    dup_ev.id = 9999ULL;
    dup_ev.trigger_time = sim.current_time();
    dup_ev.type = kEconomyCycleEventType;
    dup_ev.subsystem_id = kEconomySubsystemId;
    dup_ev.payload_a = 1ULL; // Ciclo 1 ya fue ejecutado
    SimulationTick dup_tick = {};
    dup_tick.world_time = sim.current_time();
    dup_tick.rng = &sim.rng();
    econ.on_simulation_event(dup_ev, dup_tick);
    CHECK_EQ(ctx, econ.diagnostics().duplicates_blocked, static_cast<std::uint64_t>(1));
    CHECK_EQ(ctx, econ.diagnostics().cycles_processed, static_cast<std::uint64_t>(1));
    CHECK_EQ(ctx, econ.compute_checksum(), chk_before_dup);

    // 5. Detección real de escasez (sin reservas negativas).
    CHECK(ctx, econ.set_nation_stock_safe(0, ResourceId::Oil, 0));
    const std::int64_t oil_prod = econ.nation_economy(0)->resources[static_cast<std::size_t>(ResourceId::Oil)].production;
    const std::int64_t oil_cons = econ.nation_economy(0)->resources[static_cast<std::size_t>(ResourceId::Oil)].consumption;
    if (oil_prod < oil_cons) {
        const std::uint64_t shortages_before = econ.diagnostics().shortage_events;
        sim.step_one_day();
        const NationalEconomy* ne0 = econ.nation_economy(0);
        CHECK_EQ(ctx, ne0->resources[static_cast<std::size_t>(ResourceId::Oil)].stock, static_cast<std::int64_t>(0));
        CHECK(ctx, ne0->any_shortage);
        CHECK(ctx, econ.diagnostics().shortage_events > shortages_before);
        CHECK(ctx, econ.shortage_log_count() > 0U);
    }

    // 6. Prevención de desbordamiento numérico (tope seguro max_stock_cap).
    CHECK(ctx, econ.set_nation_stock_safe(1, ResourceId::Food, ecfg.max_stock_cap));
    const std::uint64_t ovf_before = econ.diagnostics().overflows_blocked;
    sim.step_one_day();
    CHECK(ctx, econ.nation_economy(1)->resources[0].stock <= ecfg.max_stock_cap);
    CHECK(ctx, econ.diagnostics().overflows_blocked > ovf_before);

    // 7. Modificador provincial recalcula correctamente la producción efectiva nacional.
    const ProvinceEconomy* pe0 = econ.province_economy(0);
    const std::int64_t old_eff = pe0->effective_production;
    CHECK(ctx, econ.set_province_modifier_pct(0, 200));
    CHECK(ctx, econ.province_economy(0)->effective_production >= old_eff);

    // 8. Determinismo económico: dos ejecuciones idénticas producen checksum idéntico.
    auto run_det = [&](std::uint64_t& out_chk, std::uint64_t& out_cycles) {
        SimulationManager s;
        s.initialize(scfg);
        EconomySystem e;
        e.initialize(map, s, EconomyConfig{});
        s.advance_by_seconds(kSecondsPerDay * 10, TickReason::OfflineCatchUp);
        out_chk = e.compute_checksum();
        out_cycles = e.diagnostics().cycles_processed;
    };
    std::uint64_t chk_a = 0, chk_b = 0, cyc_a = 0, cyc_b = 0;
    run_det(chk_a, cyc_a);
    run_det(chk_b, cyc_b);
    CHECK_EQ(ctx, cyc_a, static_cast<std::uint64_t>(10));
    CHECK_EQ(ctx, cyc_b, static_cast<std::uint64_t>(10));
    CHECK_EQ(ctx, chk_a, chk_b);

    // 9. Comprobar metadatos y localización en español.
    CHECK_STREQ(ctx, resource_name_es(ResourceId::Food), "Alimentos");
    CHECK_STREQ(ctx, resource_name_es(ResourceId::Oil), "Petróleo");
    CHECK_STREQ(ctx, resource_name_es(ResourceId::Money), "Dinero");

    platform::shutdown();
}

} // namespace engine::tests
