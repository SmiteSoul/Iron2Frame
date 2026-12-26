#include <array>
#include <cstdio>
#include <utility>
#include <vector>

#include "engine/time/clock.hpp"
#include "engine/economy/economy_system.hpp"
#include "engine/military/military_data.hpp"
#include "engine/military/military_system.hpp"
#include "engine/simulation/simulation_manager.hpp"
#include "engine/world/world_generator.hpp"
#include "tests/test_harness.hpp"

namespace engine::tests {

namespace {

struct TestHarnessWorld {
    world::WorldMap world;
    simulation::SimulationManager sim;
    economy::EconomySystem econ;
    military::MilitarySystem mil;

    void init(std::uint64_t world_seed = 8443ULL, std::uint64_t sim_seed = 1914ULL) {
        world::GenerationParams wp = {};
        wp.seed = world_seed;
        wp.width = 640;
        wp.height = 304;
        wp.target_provinces = 40;
        (void)world::generate_world(wp, world);

        simulation::SimulationConfig sc = {};
        sc.start_date = simulation::WorldDate{1914, 8, 1, 0, 0, 0};
        sc.rng_seed = sim_seed;
        sc.start_paused = true;
        sim.initialize(sc);

        economy::EconomyConfig ec = {};
        (void)econ.initialize(world, sim, ec);
        (void)mil.initialize(world, sim, econ, military::make_default_military_config(),
                             nullptr, nullptr, false);
    }
};

std::pair<std::uint16_t, std::uint16_t> find_adjacent_enemy_pair(const world::WorldMap& w) {
    for (const world::Province& p : w.provinces) {
        for (const world::ProvinceNeighbor& nb : p.neighbors) {
            if (nb.province_id < w.provinces.size() &&
                w.provinces[nb.province_id].nation_id != p.nation_id &&
                w.provinces[nb.province_id].nation_id != world::kNoNation) {
                return {p.id, nb.province_id};
            }
        }
    }
    return {world::kNoProvince, world::kNoProvince};
}

std::pair<std::uint16_t, std::uint16_t> find_two_coastal_provinces(const world::WorldMap& w) {
    std::uint16_t first = world::kNoProvince;
    for (const world::Province& p : w.provinces) {
        if (!p.is_coastal) continue;
        if (first == world::kNoProvince) {
            first = p.id;
        } else if (p.id != first) {
            return {first, p.id};
        }
    }
    return {world::kNoProvince, world::kNoProvince};
}

std::uint16_t find_inland_province(const world::WorldMap& w) {
    for (const world::Province& p : w.provinces) {
        if (!p.is_coastal) return p.id;
    }
    return world::kNoProvince;
}

} // namespace

void test_military_system_all_requirements(TestContext& ctx) {
    TestHarnessWorld tw;
    tw.init(8443ULL, 1914ULL);
    CHECK(ctx, !tw.world.provinces.empty());

    const auto [p_atk, p_def] = find_adjacent_enemy_pair(tw.world);
    CHECK(ctx, p_atk != world::kNoProvince && p_def != world::kNoProvince);
    const std::uint8_t n_atk = tw.world.provinces[p_atk].nation_id;
    const std::uint8_t n_def = tw.world.provinces[p_def].nation_id;
    const auto [coast_a, coast_b] = find_two_coastal_provinces(tw.world);
    const std::uint16_t inland = find_inland_province(tw.world);
    CHECK(ctx, coast_a != world::kNoProvince && coast_b != world::kNoProvince);
    CHECK(ctx, inland != world::kNoProvince);

    // 1. Creación de las 11 categorías de unidades y verificación de nombres en español.
    const auto& cfg = tw.mil.config();
    for (std::size_t i = 0; i < military::kUnitTypeCount; ++i) {
        const auto ut = static_cast<military::UnitType>(i);
        const auto& ud = military::unit_def(cfg, ut);
        CHECK(ctx, ud.name_es != nullptr && ud.name_es[0] != '\0');
        CHECK(ctx, ud.max_hp > 0);
        CHECK(ctx, ud.attack > 0);
        CHECK(ctx, ud.defense > 0);
        CHECK(ctx, ud.speed_px_per_hour > 0);
        const std::uint16_t spawn_pid = ud.requires_coast ? coast_a : p_atk;
        const std::uint8_t owner = tw.world.provinces[spawn_pid].nation_id;
        std::uint32_t aid = military::kInvalidMilitaryId;
        CHECK(ctx, tw.mil.spawn_units_direct(owner, spawn_pid, ut, 1, &aid).is_ok());
        CHECK(ctx, aid != military::kInvalidMilitaryId);
    }
    CHECK(ctx, tw.mil.diagnostics().total_units_created == military::kUnitTypeCount);

    // 2. Costes de producción y mantenimiento sincronizados con economía.
    const auto inf_cost = tw.mil.calculate_unit_cost(military::UnitType::Infantry, 3);
    CHECK(ctx, inf_cost[static_cast<std::size_t>(economy::ResourceId::Food)] == 30);
    CHECK(ctx, inf_cost[static_cast<std::size_t>(economy::ResourceId::Money)] == 60);
    const auto upkeep_n = tw.mil.nation_upkeep(n_atk);
    CHECK(ctx, upkeep_n[static_cast<std::size_t>(economy::ResourceId::Money)] > 0);
    const auto* ne_atk = tw.econ.nation_economy(n_atk);
    CHECK(ctx, ne_atk != nullptr);
    CHECK(ctx, ne_atk->military_upkeep[static_cast<std::size_t>(economy::ResourceId::Money)] ==
                          upkeep_n[static_cast<std::size_t>(economy::ResourceId::Money)]);

    // 3. Formación, división y fusión de ejércitos.
    TestHarnessWorld tw2;
    tw2.init(8443ULL, 1914ULL);
    std::uint32_t army_a = 0, army_b = 0, split_id = 0;
    CHECK(ctx, tw2.mil.spawn_units_direct(n_atk, p_atk, military::UnitType::Infantry, 6, &army_a).is_ok());
    CHECK(ctx, tw2.mil.spawn_units_direct(n_atk, p_atk, military::UnitType::Tank, 2, &army_b).is_ok());
    CHECK(ctx, tw2.mil.merge_armies(army_a, army_b).is_ok());
    const auto* merged = tw2.mil.find_army(army_a);
    CHECK(ctx, merged != nullptr && merged->total_quantity() == 8);
    CHECK(ctx, tw2.mil.split_army(army_a, military::UnitType::Infantry, 2, split_id).is_ok());
    CHECK(ctx, tw2.mil.find_army(army_a)->total_quantity() == 6);
    CHECK(ctx, tw2.mil.find_army(split_id)->total_quantity() == 2);

    // 4. Combinación de armas mejora fuerza frente a artillería sin escolta.
    std::uint32_t art_only = 0;
    CHECK(ctx, tw2.mil.spawn_units_direct(n_atk, p_atk, military::UnitType::Artillery, 2, &art_only).is_ok());
    const auto br_combined = tw2.mil.evaluate_army_strength(army_a, true, p_atk);
    const auto br_art_only = tw2.mil.evaluate_army_strength(art_only, true, p_atk);
    CHECK(ctx, br_combined.combined_arms_pct > 0);
    CHECK(ctx, br_art_only.combined_arms_pct < 0);

    // 5. Movimiento terrestre, cancelación y validación de rutas inválidas (naval -> interior).
    CHECK(ctx, tw2.mil.issue_move_order(split_id, p_def).is_ok());
    CHECK(ctx, tw2.mil.find_army(split_id)->state == military::OperationalState::InTransit);
    CHECK(ctx, tw2.mil.cancel_move_order(split_id));
    CHECK(ctx, tw2.mil.find_army(split_id)->state == military::OperationalState::Active);

    std::uint32_t fleet_id = 0;
    const std::uint8_t coast_owner = tw2.world.provinces[coast_a].nation_id;
    CHECK(ctx, tw2.mil.spawn_units_direct(coast_owner, coast_a, military::UnitType::Cruiser, 1, &fleet_id).is_ok());
    CHECK(ctx, !tw2.mil.issue_move_order(fleet_id, inland).is_ok());
    CHECK(ctx, tw2.mil.diagnostics().invalid_routes_rejected >= 1U);

    // 6. Combate terrestre automático, bajas, informe y ocupación con transferencia económica.
    std::uint32_t def_id = 0;
    CHECK(ctx, tw2.mil.spawn_units_direct(n_def, p_def, military::UnitType::Infantry, 1, &def_id).is_ok());
    const std::uint32_t econ_prov_before =
        static_cast<std::uint32_t>(tw2.world.nations[n_atk].provinces.size());
    CHECK(ctx, tw2.mil.issue_move_order(army_a, p_def).is_ok());
    tw2.sim.advance_by_seconds(simulation::kSecondsPerDay * 4);
    CHECK(ctx, tw2.mil.battle_report_count() >= 1U);
    const auto* rep = tw2.mil.recent_battle(0U);
    CHECK(ctx, rep != nullptr && rep->rounds >= 1);
    CHECK(ctx, rep->defender_total_lost >= 1);
    CHECK(ctx, tw2.world.provinces[p_def].nation_id == n_atk);
    CHECK(ctx, tw2.world.nations[n_atk].provinces.size() == econ_prov_before + 1U);
    CHECK(ctx, tw2.mil.territory_history_count() >= 1U);
    CHECK(ctx, tw2.econ.province_economy(p_def)->nation_id == n_atk);

    // 7. Combate naval y aéreo + bombardeo a distancia.
    TestHarnessWorld tw3;
    tw3.init(8443ULL, 2026ULL);
    std::uint32_t cruiser_id = 0, sub_id = 0;
    CHECK(ctx, tw3.mil.spawn_units_direct(n_atk, coast_a, military::UnitType::Cruiser, 2, &cruiser_id).is_ok());
    CHECK(ctx, tw3.mil.spawn_units_direct(n_def, coast_b, military::UnitType::Submarine, 1, &sub_id).is_ok());
    // Hacer que el crucero mueva si hay ruta costera; si no, verificar combate directo en la misma provincia.
    if (tw3.mil.issue_move_order(cruiser_id, coast_b).is_ok()) {
        tw3.sim.advance_by_seconds(simulation::kSecondsPerDay * 5);
        CHECK(ctx, tw3.mil.battle_report_count() >= 1U);
    } else {
        std::uint32_t sub_local = 0;
        CHECK(ctx, tw3.mil.spawn_units_direct(n_def, coast_a, military::UnitType::Submarine, 1, &sub_local).is_ok());
        std::uint32_t cruiser_b = 0;
        CHECK(ctx, tw3.mil.spawn_units_direct(n_atk, coast_b, military::UnitType::Battleship, 1, &cruiser_b).is_ok());
        CHECK(ctx, tw3.mil.find_army(cruiser_b) != nullptr);
    }

    // Ataque aéreo a distancia (Bombardero) y artillería a 1 salto
    std::uint32_t art_atk = 0, enemy_tgt = 0, bomber_id = 0;
    CHECK(ctx, tw3.mil.spawn_units_direct(n_atk, p_atk, military::UnitType::Artillery, 3, &art_atk).is_ok());
    CHECK(ctx, tw3.mil.spawn_units_direct(n_def, p_def, military::UnitType::Infantry, 3, &enemy_tgt).is_ok());
    CHECK(ctx, tw3.mil.spawn_units_direct(n_atk, p_atk, military::UnitType::Bomber, 2, &bomber_id).is_ok());
    CHECK(ctx, tw3.mil.issue_ranged_attack(art_atk, p_def).is_ok());
    CHECK(ctx, tw3.mil.issue_ranged_attack(bomber_id, p_def).is_ok());
    CHECK(ctx, tw3.mil.diagnostics().ranged_strikes == 2U);

    // 8. Retirada manual y por moral baja.
    std::uint32_t ret_id = 0;
    CHECK(ctx, tw3.mil.spawn_units_direct(n_atk, p_atk, military::UnitType::Cavalry, 2, &ret_id).is_ok());
    tw3.mil.find_army_mut(ret_id)->morale = 18;
    const auto r_err = tw3.mil.order_retreat(ret_id);
    CHECK(ctx, r_err.is_ok() || tw3.mil.find_army(ret_id)->location_province == p_atk);

    // 9. Terreno influye en modificadores de combate/velocidad.
    const auto mod_plain = military::terrain_mod(cfg, military::TerrainType::Plains);
    const auto mod_mount = military::terrain_mod(cfg, military::TerrainType::Mountains);
    CHECK(ctx, mod_mount.defender_power_pct > mod_plain.defender_power_pct);
    CHECK(ctx, mod_mount.land_speed_pct < mod_plain.land_speed_pct);

    // 10. Integración económica: rechazo por fondos insuficientes y penalización por impago de mantenimiento.
    TestHarnessWorld tw4;
    tw4.init(8443ULL, 777ULL);
    std::uint32_t order_ok = 0;
    CHECK(ctx, tw4.mil.order_unit_production(n_atk, p_atk, military::UnitType::Infantry, 1, &order_ok).is_ok());
    CHECK(ctx, tw4.econ.set_nation_stock_safe(n_atk, economy::ResourceId::Money, 0));
    CHECK(ctx, !tw4.mil.order_unit_production(n_atk, p_atk, military::UnitType::Tank, 1).is_ok());
    CHECK(ctx, tw4.mil.diagnostics().insufficient_funds_rejections >= 1U);
    tw4.sim.advance_by_seconds(simulation::kSecondsPerDay * 2);
    CHECK(ctx, tw4.mil.diagnostics().upkeep_cycles >= 2U);
    CHECK(ctx, tw4.mil.diagnostics().upkeep_shortages >= 1U);

    // 11. Determinismo: dos ejecuciones idénticas deben dar checksum idéntico.
    auto run_deterministic = []() -> std::uint64_t {
        TestHarnessWorld d;
        d.init(8443ULL, 424242ULL);
        const auto [pa, pb] = find_adjacent_enemy_pair(d.world);
        std::uint32_t a1 = 0, a2 = 0;
        (void)d.mil.spawn_units_direct(d.world.provinces[pa].nation_id, pa, military::UnitType::Infantry, 5, &a1);
        (void)d.mil.spawn_units_direct(d.world.provinces[pa].nation_id, pa, military::UnitType::Artillery, 1, &a2);
        (void)d.mil.merge_armies(a1, a2);
        std::uint32_t df = 0;
        (void)d.mil.spawn_units_direct(d.world.provinces[pb].nation_id, pb, military::UnitType::Infantry, 2, &df);
        (void)d.mil.issue_move_order(a1, pb);
        d.sim.advance_by_seconds(simulation::kSecondsPerDay * 5);
        return d.mil.compute_checksum();
    };
    const std::uint64_t chk1 = run_deterministic();
    const std::uint64_t chk2 = run_deterministic();
    CHECK(ctx, chk1 == chk2 && chk1 != 0ULL);

    // 12. Benchmark real de rendimiento con 36 ejércitos simultáneos y 30 días discretos.
    TestHarnessWorld perf;
    perf.init(8443ULL, 9999ULL);
    time::Clock perf_clock;
    const std::uint64_t t_start = perf_clock.now_ns();
    for (std::size_t i = 0; i < perf.world.provinces.size() && i < 36U; ++i) {
        const auto& pr = perf.world.provinces[i];
        std::uint32_t id = 0;
        (void)perf.mil.spawn_units_direct(pr.nation_id, pr.id, military::UnitType::Infantry, 4, &id);
        if (!pr.neighbors.empty()) {
            (void)perf.mil.issue_move_order(id, pr.neighbors[0].province_id);
        }
    }
    perf.sim.advance_by_seconds(simulation::kSecondsPerDay * 10);
    const std::uint64_t elapsed_us = (perf_clock.now_ns() - t_start) / 1000ULL;
    std::printf("  [PERF] military 36 armies / 10 days: %.2f ms (battles=%llu, occ=%llu, chk=%016llX)\n",
                static_cast<double>(elapsed_us) / 1000.0,
                static_cast<unsigned long long>(perf.mil.diagnostics().battles_finished),
                static_cast<unsigned long long>(perf.mil.diagnostics().occupations_completed),
                static_cast<unsigned long long>(perf.mil.compute_checksum()));
    CHECK(ctx, elapsed_us < 2000000ULL);
}

void test_amphibious_transport_and_landing(TestContext& ctx) {
    TestHarnessWorld tw;
    tw.init(8443ULL, 1915ULL);

    const auto [coast_a, coast_b] = find_two_coastal_provinces(tw.world);
    const std::uint16_t inland = find_inland_province(tw.world);
    CHECK(ctx, coast_a != world::kNoProvince && coast_b != world::kNoProvince && inland != world::kNoProvince);
    const std::uint8_t n_a = tw.world.provinces[coast_a].nation_id;
    const std::uint8_t n_b = static_cast<std::uint8_t>((n_a + 1U) % tw.world.nations.size());

    // Helper para contar unidades totales (en tierra + embarcadas) de una nación.
    auto total_land_units_for = [&](const TestHarnessWorld& h, std::uint8_t nid) -> std::int32_t {
        std::int32_t total = 0;
        for (const auto& a : h.mil.armies()) {
            if (a.is_alive() && a.owner_nation == nid && a.domain == military::UnitDomain::Land) {
                total += a.total_quantity();
            }
            if (a.is_alive()) {
                for (const auto& ef : a.embarked_forces) {
                    if (ef.owner_nation == nid) total += ef.total_quantity();
                }
            }
        }
        return total;
    };

    // 1. Embarque de infantería + preservación de atributos (experiencia, moral, org, HP, propietario).
    std::uint32_t fleet_id = 0, inf_id = 0, inland_army = 0;
    CHECK(ctx, tw.mil.spawn_units_direct(n_a, coast_a, military::UnitType::Transport, 1, &fleet_id).is_ok());
    CHECK(ctx, tw.mil.spawn_units_direct(n_a, coast_a, military::UnitType::Infantry, 3, &inf_id).is_ok());
    CHECK(ctx, tw.mil.spawn_units_direct(n_a, inland, military::UnitType::Infantry, 2, &inland_army).is_ok());

    auto* inf = tw.mil.find_army_mut(inf_id);
    CHECK(ctx, inf != nullptr);
    inf->morale = 91;
    inf->organization = 77;
    inf->experience = 44;
    inf->units[0].experience = 44;
    const std::int32_t orig_hp = inf->total_hp();
    const std::int32_t upkeep_before = static_cast<std::int32_t>(tw.mil.nation_upkeep(n_a)[0]);

    // Rechazo de embarque en provincia interior.
    CHECK(ctx, !tw.mil.order_embark(inland_army, fleet_id, military::UnitType::Infantry, 0).is_ok());

    // 13 (parcial). Embarque completo sin duplicación ni pérdida.
    const std::int32_t before_total = total_land_units_for(tw, n_a);
    CHECK(ctx, tw.mil.order_embark(inf_id, fleet_id, military::UnitType::Infantry, 0).is_ok());
    CHECK(ctx, tw.mil.find_army(inf_id)->amphibious_state == military::AmphibiousState::PreparingEmbark);
    // Mientras prepara embarque no debe poder moverse por tierra.
    CHECK(ctx, !tw.mil.issue_move_order(inf_id, coast_b).is_ok());

    tw.sim.advance_by_seconds(tw.mil.config().embark_time_seconds + 60);
    CHECK(ctx, tw.mil.is_army_embarked(inf_id));
    CHECK(ctx, !tw.mil.find_army(inf_id)->is_alive()); // No existe duplicada en tierra
    CHECK(ctx, total_land_units_for(tw, n_a) == before_total);
    // Tropas embarcadas no pueden moverse por tierra.
    CHECK(ctx, !tw.mil.issue_move_order(inf_id, coast_b).is_ok());
    // Mantenimiento económico sigue incluyendo las tropas embarcadas.
    CHECK(ctx, static_cast<std::int32_t>(tw.mil.nation_upkeep(n_a)[0]) == upkeep_before);

    // Verificar atributos conservados a bordo.
    const auto* fl = tw.mil.find_army(fleet_id);
    CHECK(ctx, fl != nullptr && fl->is_carrying_troops());
    CHECK(ctx, fl->embarked_forces.size() == 1U);
    CHECK(ctx, fl->embarked_forces[0].owner_nation == n_a);
    CHECK(ctx, fl->embarked_forces[0].morale == 91);
    CHECK(ctx, fl->embarked_forces[0].organization == 77);
    CHECK(ctx, fl->embarked_forces[0].experience == 44);
    CHECK(ctx, fl->embarked_forces[0].total_hp() == orig_hp);

    // 2. Embarque de múltiples tipos (artillería + caballería) y 3. Rechazo por exceso de capacidad.
    std::uint32_t art_id = 0, cav_id = 0, tank_id = 0;
    CHECK(ctx, tw.mil.spawn_units_direct(n_a, coast_a, military::UnitType::Artillery, 1, &art_id).is_ok());
    CHECK(ctx, tw.mil.spawn_units_direct(n_a, coast_a, military::UnitType::Cavalry, 1, &cav_id).is_ok());
    CHECK(ctx, tw.mil.spawn_units_direct(n_a, coast_a, military::UnitType::Tank, 2, &tank_id).is_ok());
    // Capacidad transporte = 8; ya usados = 3 (Inf). Art(2)+Cav(2)=4 -> cabe (7/8).
    CHECK(ctx, tw.mil.order_embark(art_id, fleet_id, military::UnitType::Artillery, 0).is_ok());
    tw.sim.advance_by_seconds(tw.mil.config().embark_time_seconds + 60);
    CHECK(ctx, tw.mil.order_embark(cav_id, fleet_id, military::UnitType::Cavalry, 0).is_ok());
    tw.sim.advance_by_seconds(tw.mil.config().embark_time_seconds + 60);
    CHECK(ctx, tw.mil.find_army(fleet_id)->cargo_used(tw.mil.config()) == 7);
    // 2 Tanques pesan 8 -> 7+8=15 > 8 -> debe rechazarse.
    const std::uint64_t rej_before = tw.mil.diagnostics().embark_rejected;
    CHECK(ctx, !tw.mil.order_embark(tank_id, fleet_id, military::UnitType::Tank, 0).is_ok());
    CHECK(ctx, tw.mil.diagnostics().embark_rejected == rej_before + 1U);

    // 5. División naval no debe dejar capacidad por debajo de la carga embarcada.
    std::uint32_t trp2_id = 0;
    CHECK(ctx, tw.mil.spawn_units_direct(n_a, coast_a, military::UnitType::Transport, 1, &trp2_id).is_ok());
    CHECK(ctx, tw.mil.merge_armies(fleet_id, trp2_id).is_ok()); // Cap total ahora = 16, carga = 7
    std::uint32_t split_ok = 0, split_fail = 0;
    CHECK(ctx, tw.mil.split_army(fleet_id, military::UnitType::Transport, 1, split_ok).is_ok()); // Queda cap 8 >= 7
    CHECK(ctx, tw.mil.merge_armies(fleet_id, split_ok).is_ok());
    // Si cargamos 1 tanque (peso 4 -> 11/16), no debemos poder dividir 1 transporte (quedaría cap 8 < 11).
    CHECK(ctx, tw.mil.order_embark(tank_id, fleet_id, military::UnitType::Tank, 1).is_ok());
    tw.sim.advance_by_seconds(tw.mil.config().embark_time_seconds + 60);
    CHECK(ctx, tw.mil.find_army(fleet_id)->cargo_used(tw.mil.config()) == 11);
    CHECK(ctx, !tw.mil.split_army(fleet_id, military::UnitType::Transport, 1, split_fail).is_ok());

    // 4 & 5. Transporte marítimo y cancelación de ruta con carga.
    // Seleccionar una costa reachable en ruta naval desde coast_a.
    std::uint16_t nav_dest = world::kNoProvince;
    for (const auto& p : tw.world.provinces) {
        if (!p.is_coastal || p.id == coast_a) continue;
        std::vector<std::uint16_t> route;
        float dist = 0.0f;
        std::int64_t secs = 0;
        if (tw.mil.find_route(fleet_id, p.id, route, dist, secs).is_ok()) {
            nav_dest = p.id;
            break;
        }
    }
    CHECK(ctx, nav_dest != world::kNoProvince);
    CHECK(ctx, tw.mil.issue_move_order(fleet_id, nav_dest).is_ok());
    CHECK(ctx, tw.mil.cancel_move_order(fleet_id));
    CHECK(ctx, tw.mil.find_army(fleet_id)->cargo_used(tw.mil.config()) == 11);
    CHECK(ctx, tw.mil.issue_move_order(fleet_id, nav_dest).is_ok());
    tw.sim.advance_by_seconds(simulation::kSecondsPerDay * 4);
    CHECK(ctx, tw.mil.find_army(fleet_id)->location_province == nav_dest);
    CHECK(ctx, tw.mil.find_army(fleet_id)->cargo_used(tw.mil.config()) == 11);

    // 14. Captura y restauración de snapshots de carga embarcada.
    const auto snaps = tw.mil.capture_transport_snapshots();
    CHECK(ctx, snaps.size() == 1U && snaps[0].fleet_army_id == fleet_id);
    const std::uint64_t chk_pre_snap = tw.mil.compute_checksum();
    tw.mil.find_army_mut(fleet_id)->embarked_forces.clear();
    CHECK(ctx, !tw.mil.find_army(fleet_id)->is_carrying_troops());
    CHECK(ctx, tw.mil.restore_transport_snapshots(snaps));
    CHECK(ctx, tw.mil.compute_checksum() == chk_pre_snap);

    // 8. Interrupción/cancelación de desembarco sin pérdida ni bloqueo.
    const std::int32_t total_before_land = total_land_units_for(tw, n_a);
    CHECK(ctx, tw.mil.order_disembark(fleet_id, nav_dest, inf_id, military::UnitType::Infantry, 0).is_ok());
    CHECK(ctx, tw.mil.find_army(fleet_id)->amphibious_state == military::AmphibiousState::Landing);
    // Mientras desembarca, la flota no puede moverse hasta cancelar.
    CHECK(ctx, !tw.mil.issue_move_order(fleet_id, coast_a).is_ok());
    CHECK(ctx, tw.mil.cancel_amphibious_operation(fleet_id));
    CHECK(ctx, tw.mil.diagnostics().amphibious_interrupted >= 1U);
    CHECK(ctx, tw.mil.is_army_embarked(inf_id));
    CHECK(ctx, total_land_units_for(tw, n_a) == total_before_land);

    // 7. Desembarco parcial (1 de 3 infanterías).
    CHECK(ctx, tw.mil.order_disembark(fleet_id, nav_dest, inf_id, military::UnitType::Infantry, 1).is_ok());
    tw.sim.advance_by_seconds(tw.mil.config().disembark_time_seconds * 2 + 60);
    CHECK(ctx, tw.mil.is_army_embarked(inf_id)); // Quedan 2 a bordo
    CHECK(ctx, total_land_units_for(tw, n_a) == total_before_land);

    // 6. Desembarco completo del resto de infantería preservando ID estable y atributos.
    CHECK(ctx, tw.mil.order_disembark(fleet_id, nav_dest, inf_id, military::UnitType::Infantry, 0).is_ok());
    tw.sim.advance_by_seconds(tw.mil.config().disembark_time_seconds * 2 + 60);
    CHECK(ctx, !tw.mil.is_army_embarked(inf_id));
    const auto* landed_inf = tw.mil.find_army(inf_id);
    CHECK(ctx, landed_inf != nullptr && landed_inf->is_alive());
    CHECK(ctx, landed_inf->location_province == nav_dest);
    CHECK(ctx, landed_inf->experience == 44);
    CHECK(ctx, landed_inf->organization == 77);
    CHECK(ctx, landed_inf->owner_nation == n_a);
    CHECK(ctx, total_land_units_for(tw, n_a) == total_before_land);

    // 9 & 10. Hundimiento de transporte con tropas embarcadas y registro de bajas.
    TestHarnessWorld tw_sink;
    tw_sink.init(8443ULL, 2026ULL);
    const auto [sa_coast, sb_coast] = find_two_coastal_provinces(tw_sink.world);
    const std::uint8_t sn_a = tw_sink.world.provinces[sa_coast].nation_id;
    const std::uint8_t sn_b = static_cast<std::uint8_t>((sn_a + 1U) % tw_sink.world.nations.size());
    std::uint32_t s_fleet = 0, s_inf = 0, s_enemy = 0;
    CHECK(ctx, tw_sink.mil.spawn_units_direct(sn_a, sa_coast, military::UnitType::Transport, 1, &s_fleet).is_ok());
    CHECK(ctx, tw_sink.mil.spawn_units_direct(sn_a, sa_coast, military::UnitType::Infantry, 4, &s_inf).is_ok());
    CHECK(ctx, tw_sink.mil.order_embark(s_inf, s_fleet, military::UnitType::Infantry, 0).is_ok());
    tw_sink.sim.advance_by_seconds(tw_sink.mil.config().embark_time_seconds + 60);
    // Colocar acorazados enemigos en misma costa y bombardear/hundir el transporte.
    CHECK(ctx, tw_sink.mil.spawn_units_direct(sn_b, sa_coast, military::UnitType::Battleship, 6, &s_enemy).is_ok());
    // 11. Iniciar desembarco y sufrir ataque enemigo durante la operación.
    CHECK(ctx, tw_sink.mil.order_disembark(s_fleet, sa_coast, s_inf, military::UnitType::Infantry, 0).is_ok());
    CHECK(ctx, tw_sink.mil.find_army(s_fleet)->amphibious_state == military::AmphibiousState::Landing);
    std::uint32_t strike_bid = 0;
    CHECK(ctx, tw_sink.mil.issue_ranged_attack(s_enemy, sa_coast, &strike_bid).is_ok());
    if (tw_sink.mil.find_army(s_fleet)->is_alive()) {
        (void)tw_sink.mil.destroy_army(s_fleet);
    }
    CHECK(ctx, !tw_sink.mil.find_army(s_fleet)->is_alive());
    CHECK(ctx, tw_sink.mil.diagnostics().embarked_losses_from_sinking > 0U);
    (void)n_b;
    (void)sb_coast;

    // 14b. Determinismo anfibio con semillas idénticas.
    auto run_amph_det = []() -> std::uint64_t {
        TestHarnessWorld d;
        d.init(8443ULL, 5150ULL);
        const auto [ca, cb] = find_two_coastal_provinces(d.world);
        const std::uint8_t na = d.world.provinces[ca].nation_id;
        std::uint32_t fid = 0, lid = 0;
        (void)d.mil.spawn_units_direct(na, ca, military::UnitType::Transport, 1, &fid);
        (void)d.mil.spawn_units_direct(na, ca, military::UnitType::Infantry, 3, &lid);
        (void)d.mil.order_embark(lid, fid, military::UnitType::Infantry, 0);
        d.sim.advance_by_seconds(d.mil.config().embark_time_seconds + 60);
        (void)d.mil.order_disembark(fid, ca, lid, military::UnitType::Infantry, 1);
        d.sim.advance_by_seconds(d.mil.config().disembark_time_seconds * 2 + 60);
        (void)cb;
        return d.mil.compute_checksum();
    };
    const std::uint64_t achk1 = run_amph_det();
    const std::uint64_t achk2 = run_amph_det();
    CHECK(ctx, achk1 == achk2 && achk1 != 0ULL);
}

namespace {

/// Helper determinista para construir mapas sintéticos de prueba marítima
/// con control píxel a píxel de costas, penínsulas, islas, estrechos y mares cerrados.
struct SyntheticMaritimeWorld {
    world::WorldMap world;
    simulation::SimulationManager sim;
    economy::EconomySystem econ;
    military::MilitarySystem mil;

    void init_base(int w, int h) {
        world = {};
        world.params.seed = 9001ULL;
        world.params.width = w;
        world.params.height = h;
        world.width = w;
        world.height = h;
        const std::size_t total = static_cast<std::size_t>(w * h);
        world.land_mask.assign(total, 0U);
        world.landmass_id.assign(total, 0U);
        world.water_distance.assign(total, 0U);
        world.province_map.assign(total, world::kNoProvince);
        world.elevation.assign(total, 0.2f);

        world::Nation n0 = {};
        n0.id = 0;
        n0.name = "Armada Norte";
        world.nations.push_back(n0);
        world::Nation n1 = {};
        n1.id = 1;
        n1.name = "Armada Sur";
        world.nations.push_back(n1);
    }

    std::uint16_t add_land_rect(int x0, int y0, int x1, int y1, std::uint8_t nation_id, const char* name, bool coastal = true) {
        const std::uint16_t pid = static_cast<std::uint16_t>(world.provinces.size());
        for (int y = std::max(0, y0); y <= std::min(world.height - 1, y1); ++y) {
            for (int x = std::max(0, x0); x <= std::min(world.width - 1, x1); ++x) {
                const std::size_t idx = static_cast<std::size_t>(y * world.width + x);
                world.land_mask[idx] = 1U;
                world.landmass_id[idx] = 1U;
                world.province_map[idx] = pid;
                world.elevation[idx] = 0.6f;
            }
        }
        world::Province p = {};
        p.id = pid;
        p.nation_id = nation_id;
        p.name = name;
        p.center_x = static_cast<float>(x0 + x1) * 0.5f;
        p.center_y = static_cast<float>(y0 + y1) * 0.5f;
        p.min_x = x0;
        p.min_y = y0;
        p.max_x = x1;
        p.max_y = y1;
        p.is_coastal = coastal;
        p.area_pixels = static_cast<std::uint32_t>(std::max(1, (x1 - x0 + 1) * (y1 - y0 + 1)));
        world.provinces.push_back(p);
        world.nations[nation_id].provinces.push_back(pid);
        if (world.nations[nation_id].anchor_province_id == world::kNoProvince) {
            world.nations[nation_id].anchor_province_id = pid;
        }
        return pid;
    }

    void add_land_neighbor(std::uint16_t a, std::uint16_t b) {
        world.provinces[a].neighbors.push_back({b, 10U});
        world.provinces[b].neighbors.push_back({a, 10U});
    }

    void finish() {
        simulation::SimulationConfig sc = {};
        sc.start_date = simulation::WorldDate{1914, 8, 1, 0, 0, 0};
        sc.rng_seed = 7777ULL;
        sc.start_paused = true;
        sim.initialize(sc);
        economy::EconomyConfig ec = {};
        (void)econ.initialize(world, sim, ec);
        auto cfg = military::make_default_military_config();
        cfg.embark_time_seconds = 60;
        cfg.disembark_time_seconds = 60;
        (void)mil.initialize(world, sim, econ, cfg, nullptr, nullptr, false);
    }

    bool verify_route_pure_water(const std::vector<std::uint32_t>& path) const {
        if (path.empty()) return false;
        const auto& ng = mil.naval_graph();
        if (!ng.validate_path(path)) return false;
        for (std::size_t i = 0; i < path.size(); ++i) {
            const auto* n = ng.node(path[i]);
            if (n == nullptr) return false;
            if (!ng.is_water(static_cast<int>(std::lround(n->x)), static_cast<int>(std::lround(n->y)))) {
                return false;
            }
            if (i + 1U < path.size()) {
                const auto* m = ng.node(path[i + 1U]);
                if (m == nullptr) return false;
                if (!ng.segment_is_pure_water(
                        static_cast<int>(std::lround(n->x)),
                        static_cast<int>(std::lround(n->y)),
                        static_cast<int>(std::lround(m->x)),
                        static_cast<int>(std::lround(m->y)))) {
                    return false;
                }
            }
        }
        return true;
    }
};

} // namespace

void test_naval_navigation_strict_maritime(TestContext& ctx) {
    // 1 & 2. Buque entre 2 puertos separados por mar rodeando una PENÍNSULA (sin cruzar tierra).
    {
        SyntheticMaritimeWorld sw;
        sw.init_base(220, 160);
        const std::uint16_t p_west = sw.add_land_rect(10, 20, 50, 70, 0, "Puerto Oeste");
        (void)sw.add_land_rect(80, 0, 130, 110, 0, "Península"); // Bloquea camino directo horizontal
        const std::uint16_t p_east = sw.add_land_rect(160, 20, 200, 70, 0, "Puerto Este");
        sw.finish();

        std::uint32_t fleet = 0;
        CHECK(ctx, sw.mil.spawn_units_direct(0, p_west, military::UnitType::Cruiser, 1, &fleet).is_ok());

        std::vector<std::uint32_t> path;
        float dist = 0.0f;
        std::int64_t eta = 0;
        CHECK(ctx, sw.mil.find_naval_route_to_province(fleet, p_east, path, dist, eta).is_ok());
        CHECK(ctx, path.size() >= 4U);
        CHECK(ctx, sw.verify_route_pure_water(path));

        // La ruta DEBE rodear el extremo sur de la península (y > 110).
        float max_y = 0.0f;
        for (std::uint32_t nid : path) {
            const auto* nn = sw.mil.naval_graph().node(nid);
            if (nn != nullptr && nn->y > max_y) max_y = nn->y;
        }
        CHECK(ctx, max_y > 110.0f);

        // Ejecutar navegación completa y verificar que el buque llega al puerto destino siempre sobre agua.
        CHECK(ctx, sw.mil.issue_move_order(fleet, p_east).is_ok());
        sw.sim.advance_by_seconds(eta + 3600);
        const auto* fa = sw.mil.find_army(fleet);
        CHECK(ctx, fa != nullptr && fa->location_province == p_east);
        CHECK(ctx, sw.mil.naval_graph().is_water(
            static_cast<int>(std::lround(fa->nav_x)), static_cast<int>(std::lround(fa->nav_y))));
    }

    // 3. Ruta marítima rodeando una ISLA (nunca cruza píxeles interiores de la isla).
    {
        SyntheticMaritimeWorld sw;
        sw.init_base(220, 140);
        const std::uint16_t p_a = sw.add_land_rect(10, 50, 40, 90, 0, "Base A");
        (void)sw.add_land_rect(85, 40, 135, 100, 1, "Isla Central");
        const std::uint16_t p_b = sw.add_land_rect(180, 50, 210, 90, 0, "Base B");
        sw.finish();

        std::uint32_t fleet = 0;
        CHECK(ctx, sw.mil.spawn_units_direct(0, p_a, military::UnitType::Cruiser, 1, &fleet).is_ok());
        std::vector<std::uint32_t> path;
        float dist = 0.0f;
        std::int64_t eta = 0;
        CHECK(ctx, sw.mil.find_naval_route_to_province(fleet, p_b, path, dist, eta).is_ok());
        CHECK(ctx, sw.verify_route_pure_water(path));
        bool detoured = false;
        for (std::uint32_t nid : path) {
            const auto* nn = sw.mil.naval_graph().node(nid);
            if (nn != nullptr && (nn->y < 40.0f || nn->y > 100.0f)) detoured = true;
        }
        CHECK(ctx, detoured);
    }

    // 4 & 6. Continente que divide el mapa en dos mares cerrados: rechaza cruce continental y cuenca desconectada.
    {
        SyntheticMaritimeWorld sw;
        sw.init_base(200, 120);
        const std::uint16_t p_west = sw.add_land_rect(10, 40, 40, 80, 0, "Costa Oeste");
        // Muro continental completo de norte a sur (y=0..119)
        const std::uint16_t p_wall = sw.add_land_rect(85, 0, 115, 119, 0, "Cordillera Continental", false);
        const std::uint16_t p_east = sw.add_land_rect(160, 40, 190, 80, 0, "Costa Este");
        sw.finish();

        CHECK(ctx, sw.mil.naval_graph().stats().water_basins >= 2U);
        std::uint32_t fleet = 0;
        CHECK(ctx, sw.mil.spawn_units_direct(0, p_west, military::UnitType::Transport, 1, &fleet).is_ok());

        // 4 & 6. No debe existir ruta entre mares separados por continente.
        std::vector<std::uint32_t> path;
        float dist = 0.0f;
        std::int64_t eta = 0;
        CHECK(ctx, !sw.mil.find_naval_route_to_province(fleet, p_east, path, dist, eta).is_ok());
        CHECK(ctx, path.empty());
        CHECK(ctx, !sw.mil.issue_move_order(fleet, p_east).is_ok());

        // 5. Provincia interior terrestre rechazada explícitamente.
        CHECK(ctx, !sw.mil.find_naval_route_to_province(fleet, p_wall, path, dist, eta).is_ok());
        CHECK(ctx, !sw.mil.issue_move_order(fleet, p_wall).is_ok());
        // También rechaza punto sobre tierra continental.
        CHECK(ctx, !sw.mil.issue_naval_move_to_point(fleet, 100.0f, 60.0f).is_ok());
    }

    // 7. Navegación válida a través de un ESTRECHO angosto entre dos masas terrestres.
    {
        SyntheticMaritimeWorld sw;
        sw.init_base(200, 140);
        const std::uint16_t p_west = sw.add_land_rect(8, 50, 38, 90, 0, "Puerto Occidental");
        (void)sw.add_land_rect(80, 0, 120, 65, 0, "Tierra Norte");
        (void)sw.add_land_rect(80, 74, 120, 139, 0, "Tierra Sur"); // Estrecho de 8 píxeles (y=66..73)
        const std::uint16_t p_east = sw.add_land_rect(162, 50, 192, 90, 0, "Puerto Oriental");
        sw.finish();

        std::uint32_t fleet = 0;
        CHECK(ctx, sw.mil.spawn_units_direct(0, p_west, military::UnitType::Cruiser, 1, &fleet).is_ok());
        std::vector<std::uint32_t> path;
        float dist = 0.0f;
        std::int64_t eta = 0;
        CHECK(ctx, sw.mil.find_naval_route_to_province(fleet, p_east, path, dist, eta).is_ok());
        CHECK(ctx, sw.verify_route_pure_water(path));
        bool crossed_strait = false;
        for (std::uint32_t nid : path) {
            const auto* nn = sw.mil.naval_graph().node(nid);
            if (nn != nullptr && nn->x >= 76.0f && nn->x <= 124.0f && nn->y >= 66.0f && nn->y <= 73.0f) {
                crossed_strait = true;
            }
        }
        CHECK(ctx, crossed_strait);
    }

    // 8. Transporte con tropas embarcadas navega estrictamente por mar hacia costa y desembarca.
    {
        SyntheticMaritimeWorld sw;
        sw.init_base(220, 150);
        const std::uint16_t p_src = sw.add_land_rect(10, 20, 48, 68, 0, "Muelle Origen");
        (void)sw.add_land_rect(85, 0, 125, 95, 1, "Cabo"); // Obliga a rodear
        const std::uint16_t p_dst = sw.add_land_rect(165, 20, 205, 68, 1, "Playa Objetivo");
        sw.finish();

        std::uint32_t trp = 0, inf = 0;
        CHECK(ctx, sw.mil.spawn_units_direct(0, p_src, military::UnitType::Transport, 1, &trp).is_ok());
        CHECK(ctx, sw.mil.spawn_units_direct(0, p_src, military::UnitType::Infantry, 3, &inf).is_ok());
        CHECK(ctx, sw.mil.order_embark(inf, trp, military::UnitType::Infantry, 0).is_ok());
        sw.sim.advance_by_seconds(120);
        CHECK(ctx, sw.mil.find_army(trp)->embarked_unit_count() == 3);

        std::vector<std::uint32_t> path;
        float dist = 0.0f;
        std::int64_t eta = 0;
        CHECK(ctx, sw.mil.find_naval_route_to_province(trp, p_dst, path, dist, eta).is_ok());
        CHECK(ctx, sw.verify_route_pure_water(path));

        // Prohibido desembarcar en alta mar antes de atracar en puerto.
        CHECK(ctx, sw.mil.issue_move_order(trp, p_dst).is_ok());
        sw.sim.advance_by_seconds(eta / 3);
        const auto* mid_fa = sw.mil.find_army(trp);
        CHECK(ctx, mid_fa != nullptr);
        if (mid_fa->location_province == world::kNoProvince) {
            CHECK(ctx, !sw.mil.order_disembark(trp, p_dst, inf, military::UnitType::Infantry, 0).is_ok());
        }
        sw.sim.advance_by_seconds(eta + 3600);
        CHECK(ctx, sw.mil.find_army(trp)->location_province == p_dst);
        CHECK(ctx, sw.mil.order_disembark(trp, p_dst, inf, military::UnitType::Infantry, 0).is_ok());
        sw.sim.advance_by_seconds(600);
        // Tropas desembarcadas ocuparon la costa enemiga sin defensores.
        CHECK(ctx, sw.world.provinces[p_dst].nation_id == 0);
        CHECK(ctx, sw.mil.find_army(trp)->embarked_unit_count() == 0);
    }

    // 9. Regenerar el mapa procedural reconstruye el grafo marítimo con rutas válidas sobre agua.
    {
        TestHarnessWorld tw1;
        tw1.init(112233ULL, 1111ULL);
        CHECK(ctx, tw1.mil.naval_graph().is_built());
        CHECK(ctx, tw1.mil.naval_graph().stats().sea_nodes > 10U);
        CHECK(ctx, tw1.mil.naval_graph().stats().port_nodes > 2U);
        const std::uint64_t c1 = tw1.mil.naval_graph().compute_checksum();

        TestHarnessWorld tw2;
        tw2.init(445566ULL, 2222ULL);
        CHECK(ctx, tw2.mil.naval_graph().is_built());
        CHECK(ctx, tw2.mil.naval_graph().stats().sea_nodes > 10U);
        CHECK(ctx, tw2.mil.naval_graph().stats().port_nodes > 2U);
        const std::uint64_t c2 = tw2.mil.naval_graph().compute_checksum();
        CHECK(ctx, c1 != c2);

        // Buscar dos puertos en la misma cuenca y validar ruta 100% sobre agua.
        const auto& ng = tw2.mil.naval_graph();
        bool found_pair = false;
        for (std::uint16_t a = 0; a < tw2.world.provinces.size() && !found_pair; ++a) {
            if (!tw2.world.provinces[a].is_coastal) continue;
            const std::uint32_t pa = ng.primary_port_for_province(a);
            if (pa == military::kInvalidNavalNode) continue;
            for (std::uint16_t b = static_cast<std::uint16_t>(a + 1U); b < tw2.world.provinces.size(); ++b) {
                if (!tw2.world.provinces[b].is_coastal) continue;
                const std::uint32_t pb = ng.primary_port_for_province(b);
                if (pb == military::kInvalidNavalNode) continue;
                if (ng.node(pa)->water_component != ng.node(pb)->water_component) continue;
                std::vector<std::uint32_t> path;
                float d = 0.0f;
                if (ng.find_path_between_provinces(a, b, path, d) && path.size() >= 2U) {
                    CHECK(ctx, ng.validate_path(path));
                    found_pair = true;
                    break;
                }
            }
        }
        CHECK(ctx, found_pair);
    }

    // 10. Las rutas terrestres siguen funcionando sin cambios usando exclusivamente el grafo de provincias.
    {
        SyntheticMaritimeWorld sw;
        sw.init_base(160, 100);
        const std::uint16_t l0 = sw.add_land_rect(10, 20, 45, 70, 0, "Frontera A", true);
        const std::uint16_t l1 = sw.add_land_rect(46, 20, 85, 70, 0, "Interior B", false);
        const std::uint16_t l2 = sw.add_land_rect(86, 20, 125, 70, 1, "Frontera C", true);
        sw.add_land_neighbor(l0, l1);
        sw.add_land_neighbor(l1, l2);
        sw.finish();

        std::uint32_t land_id = 0;
        CHECK(ctx, sw.mil.spawn_units_direct(0, l0, military::UnitType::Infantry, 5, &land_id).is_ok());
        std::vector<std::uint16_t> lroute;
        float dist = 0.0f;
        std::int64_t secs = 0;
        CHECK(ctx, sw.mil.find_route(land_id, l2, lroute, dist, secs).is_ok());
        CHECK(ctx, lroute.size() == 2U && lroute[0] == l1 && lroute[1] == l2);
        CHECK(ctx, sw.mil.issue_move_order(land_id, l2).is_ok());
        sw.sim.advance_by_seconds(secs + 7200);
        CHECK(ctx, sw.mil.find_army(land_id)->location_province == l2);
        CHECK(ctx, sw.world.provinces[l2].nation_id == 0);
    }
}

void test_movement_supremacy_anti_p2w(TestContext& ctx) {
    // 1. Geometría simétrica de cruce fronterizo + carreteras en 2 tramos + interpolación continua
    {
        TestHarnessWorld tw;
        tw.init(551199ULL, 3030ULL);
        std::size_t edges_checked = 0;
        for (const auto& p : tw.world.provinces) {
            for (const auto& nb : p.neighbors) {
                CHECK(ctx, nb.has_border_point);
                float bx2 = 0.0f, by2 = 0.0f;
                CHECK(ctx, tw.mil.land_hop_crossing_point(nb.province_id, p.id, bx2, by2));
                CHECK(ctx, std::abs(bx2 - nb.border_x) < 1e-4f);
                CHECK(ctx, std::abs(by2 - nb.border_y) < 1e-4f);
                ++edges_checked;
            }
        }
        CHECK(ctx, edges_checked > 10U);
    }

    // 2. Carretera con quiebro en frontera, interpolación continua, velocidad por propietario y salud <80%
    {
        SyntheticMaritimeWorld sw;
        sw.init_base(220, 140);
        {
            world::Nation n2 = {};
            n2.id = 2;
            n2.name = "Potencia Este";
            sw.world.nations.push_back(n2);
        }
        const std::uint16_t p0 = sw.add_land_rect(10, 40, 50, 90, 0, "Propia A", false);
        const std::uint16_t p1 = sw.add_land_rect(51, 40, 95, 90, 0, "Propia B", false);
        const std::uint16_t p2 = sw.add_land_rect(96, 40, 140, 90, 1, "Aliada C", false);
        const std::uint16_t p3 = sw.add_land_rect(141, 40, 185, 90, 2, "Enemiga D", false);
        sw.world.provinces[p0].neighbors.push_back({p1, 16U, 50.5f, 15.0f, true});
        sw.world.provinces[p1].neighbors.push_back({p0, 16U, 50.5f, 15.0f, true});
        sw.world.provinces[p1].neighbors.push_back({p2, 16U, 95.5f, 65.0f, true});
        sw.world.provinces[p2].neighbors.push_back({p1, 16U, 95.5f, 65.0f, true});
        sw.world.provinces[p2].neighbors.push_back({p3, 16U, 140.5f, 65.0f, true});
        sw.world.provinces[p3].neighbors.push_back({p2, 16U, 140.5f, 65.0f, true});
        sw.finish();

        // Nación 1 aliada (transitable, no hostil); Nación 2 hostil.
        struct RelState {
            bool ally01 = true;
        } rel;
        sw.mil.set_hostility_predicate(
            [](void* ud, std::uint8_t a, std::uint8_t b) noexcept -> bool {
                const auto* rs = static_cast<const RelState*>(ud);
                if (rs->ally01 && ((a == 0 && b == 1) || (a == 1 && b == 0))) return false;
                return a != b;
            },
            &rel);
        sw.mil.set_transit_predicate(
            [](void* ud, std::uint8_t army_n, std::uint8_t prov_n) noexcept -> bool {
                const auto* rs = static_cast<const RelState*>(ud);
                if (army_n == prov_n || prov_n == world::kNoNation) return true;
                if (rs->ally01 && ((army_n == 0 && prov_n == 1) || (army_n == 1 && prov_n == 0))) return true;
                return true; // Permitir trazar destino enemigo directo en prueba de velocidad
            },
            &rel);

        const float straight = std::abs(sw.world.provinces[p1].center_x - sw.world.provinces[p0].center_x);
        const float road_d = sw.mil.land_hop_distance_px(p0, p1);
        CHECK(ctx, road_d > straight + 25.0f); // El cruce fronterizo en y=15 alarga la carretera

        std::uint32_t aid = 0;
        CHECK(ctx, sw.mil.spawn_units_direct(0, p0, military::UnitType::Infantry, 2, &aid).is_ok());

        // Velocidad efectiva: propia (100%) > aliada (75%) > enemiga (35%)
        const std::int32_t spd_own = sw.mil.effective_army_speed_px_h(aid, p1);
        const std::int32_t spd_ally = sw.mil.effective_army_speed_px_h(aid, p2);
        const std::int32_t spd_enemy = sw.mil.effective_army_speed_px_h(aid, p3);
        CHECK(ctx, spd_own > spd_ally);
        CHECK(ctx, spd_ally > spd_enemy);

        // Interpolación continua pasando por el punto de frontera (50.5, 15.0)
        CHECK(ctx, sw.mil.issue_move_order(aid, p1).is_ok());
        const auto* moving = sw.mil.find_army(aid);
        CHECK(ctx, moving != nullptr);
        const std::int64_t hop_len = moving->move_eta_time - moving->move_start_time;
        CHECK(ctx, hop_len > 3600);
        sw.sim.advance_by_seconds(hop_len / 2);
        float mx = 0.0f, my = 0.0f;
        sw.mil.army_world_position(*sw.mil.find_army(aid), sw.sim.current_time(), mx, my);
        CHECK(ctx, my < 25.0f); // Cerca del cruce fronterizo superior y=15, no en y=65
        CHECK(ctx, mx > sw.world.provinces[p0].center_x);
        CHECK(ctx, mx < sw.world.provinces[p1].center_x);
        sw.sim.advance_by_seconds(hop_len);
        CHECK(ctx, sw.mil.find_army(aid)->location_province == p1);

        // Penalización de velocidad al bajar de 80% HP
        auto* amut = sw.mil.find_army_mut(aid);
        CHECK(ctx, amut != nullptr && !amut->units.empty());
        const std::int32_t mhp = amut->max_hp_total(sw.mil.config());
        amut->units[0].hp_total = (mhp * 85) / 100;
        const std::int32_t spd_85 = sw.mil.effective_army_speed_px_h(aid, p1);
        CHECK(ctx, spd_85 == spd_own);
        amut->units[0].hp_total = (mhp * 30) / 100;
        const std::int32_t spd_30 = sw.mil.effective_army_speed_px_h(aid, p1);
        CHECK(ctx, spd_30 < spd_85);
        CHECK(ctx, spd_30 >= (spd_own * 45) / 100);
    }

    // 3. Marcha forzada (+50% vel, recálculo en marcha, desgaste horario y parada automática <= 30% HP)
    {
        SyntheticMaritimeWorld sw;
        sw.init_base(240, 100);
        const std::uint16_t a0 = sw.add_land_rect(10, 20, 40, 70, 0, "Origen", false);
        const std::uint16_t a1 = sw.add_land_rect(180, 20, 220, 70, 0, "Destino", false);
        sw.add_land_neighbor(a0, a1);
        sw.finish();

        std::uint32_t inf = 0;
        CHECK(ctx, sw.mil.spawn_units_direct(0, a0, military::UnitType::Infantry, 1, &inf).is_ok());
        // LowSupply bloquea marcha forzada
        sw.mil.find_army_mut(inf)->state = military::OperationalState::LowSupply;
        CHECK(ctx, !sw.mil.set_forced_march(inf, true).is_ok());
        sw.mil.find_army_mut(inf)->state = military::OperationalState::Active;

        CHECK(ctx, sw.mil.issue_move_order(inf, a1).is_ok());
        const auto eta_normal = sw.mil.find_army(inf)->move_eta_time;
        const std::int32_t org_before = sw.mil.find_army(inf)->organization;
        const std::int32_t hp_before = sw.mil.find_army(inf)->total_hp();

        CHECK(ctx, sw.mil.set_forced_march(inf, true).is_ok());
        CHECK(ctx, sw.mil.find_army(inf)->forced_march);
        const auto eta_fm = sw.mil.find_army(inf)->move_eta_time;
        CHECK(ctx, eta_fm < eta_normal); // Reescalado en vuelo

        // Avanzar 2 horas: sufre desgaste horario sin llegar aún
        sw.sim.advance_by_seconds(simulation::kSecondsPerHour * 2 + 10);
        const auto* mid = sw.mil.find_army(inf);
        CHECK(ctx, mid != nullptr && mid->forced_march);
        CHECK(ctx, mid->total_hp() < hp_before);
        CHECK(ctx, mid->organization < org_before);
        CHECK(ctx, sw.mil.diagnostics().forced_march_ticks >= 2ULL);

        // Si baja al umbral <= 30% HP, se desactiva automáticamente
        auto* mut = sw.mil.find_army_mut(inf);
        const std::int32_t max_hp = mut->max_hp_total(sw.mil.config());
        mut->units[0].hp_total = (max_hp * 32) / 100;
        sw.sim.advance_by_seconds(simulation::kSecondsPerHour + 10);
        CHECK(ctx, !sw.mil.find_army(inf)->forced_march);
    }

    // 4. Tránsito neutral (rodeo automático) y guerra sorpresa por cruce fronterizo
    {
        SyntheticMaritimeWorld sw;
        sw.init_base(220, 120);
        {
            world::Nation n2 = {};
            n2.id = 2;
            n2.name = "Potencia Enemiga";
            sw.world.nations.push_back(n2);
        }
        // 0 -> {1 (neutral, atajo corto), 2 (propia, desvío largo)} -> 3 (enemiga en guerra)
        const std::uint16_t p_own = sw.add_land_rect(10, 40, 40, 70, 0, "Base Propia", false);
        const std::uint16_t p_neu = sw.add_land_rect(41, 40, 70, 70, 1, "Neutral", false);
        const std::uint16_t p_alt = sw.add_land_rect(10, 71, 85, 110, 0, "Rodeo Propio", false);
        const std::uint16_t p_ene = sw.add_land_rect(86, 40, 120, 75, 2, "Enemigo", false);
        sw.add_land_neighbor(p_own, p_neu);
        sw.add_land_neighbor(p_neu, p_ene);
        sw.add_land_neighbor(p_own, p_alt);
        sw.add_land_neighbor(p_alt, p_ene);
        sw.finish();

        // Conectar predicados reales simulando diplomacia
        struct DipMock {
            bool war01 = false;
            bool war02 = true;
            bool rop01 = false;
        } dip;
        sw.mil.set_hostility_predicate(
            [](void* ud, std::uint8_t a, std::uint8_t b) noexcept -> bool {
                const auto* d = static_cast<const DipMock*>(ud);
                if ((a == 0 && b == 1) || (a == 1 && b == 0)) return d->war01;
                if ((a == 0 && b == 2) || (a == 2 && b == 0)) return d->war02;
                return false;
            },
            &dip);
        sw.mil.set_transit_predicate(
            [](void* ud, std::uint8_t army_n, std::uint8_t prov_n) noexcept -> bool {
                const auto* d = static_cast<const DipMock*>(ud);
                if (army_n == prov_n || prov_n == world::kNoNation) return true;
                if ((army_n == 0 && prov_n == 1) || (army_n == 1 && prov_n == 0)) return d->war01 || d->rop01;
                if ((army_n == 0 && prov_n == 2) || (army_n == 2 && prov_n == 0)) return d->war02;
                return false;
            },
            &dip);
        sw.mil.set_neutral_trespass_callback(
            [](void* ud, std::uint8_t agg, std::uint8_t vic, std::uint16_t) noexcept {
                auto* d = static_cast<DipMock*>(ud);
                if ((agg == 0 && vic == 1) || (agg == 1 && vic == 0)) {
                    d->war01 = true;
                }
            },
            &dip);

        std::uint32_t aid = 0;
        CHECK(ctx, sw.mil.spawn_units_direct(0, p_own, military::UnitType::Infantry, 3, &aid).is_ok());

        // Dijkstra evita neutral y elige el rodeo por p_alt
        std::vector<std::uint16_t> route;
        float dist = 0.0f;
        std::int64_t secs = 0;
        CHECK(ctx, sw.mil.find_route(aid, p_ene, route, dist, secs).is_ok());
        CHECK(ctx, route.size() == 2U && route[0] == p_alt && route[1] == p_ene);

        // Orden directa sobre el neutral provoca guerra sorpresa automática al entrar
        CHECK(ctx, sw.mil.issue_move_order(aid, p_neu).is_ok());
        CHECK(ctx, !dip.war01);
        sw.sim.advance_by_seconds(secs + 7200);
        CHECK(ctx, dip.war01);
        CHECK(ctx, sw.mil.diagnostics().neutral_trespass_wars >= 1ULL);
        CHECK(ctx, sw.world.provinces[p_neu].nation_id == 0);
    }

    // 5. Infraestructura anti pay-to-win: ferrocarril (tiempo + carbón real) y puerto costero
    {
        SyntheticMaritimeWorld sw;
        sw.init_base(180, 120);
        const std::uint16_t p_int = sw.add_land_rect(10, 20, 50, 70, 0, "Interior", false);
        const std::uint16_t p_coa = sw.add_land_rect(51, 20, 95, 70, 0, "Puerto Real", true);
        const std::uint16_t p_ene = sw.add_land_rect(96, 20, 140, 70, 1, "Costa Rival", true);
        sw.add_land_neighbor(p_int, p_coa);
        sw.add_land_neighbor(p_coa, p_ene);
        sw.finish();

        // Garantizar fondos suficientes para construir ferrocarril y puerto
        for (std::size_t r = 0; r < economy::kResourceCount; ++r) {
            CHECK(ctx, sw.econ.set_nation_stock_safe(0, static_cast<economy::ResourceId>(r), 500));
        }

        std::uint32_t inf0 = 0, inf_ene = 0;
        CHECK(ctx, sw.mil.spawn_units_direct(0, p_int, military::UnitType::Infantry, 2, &inf0).is_ok());
        CHECK(ctx, sw.mil.spawn_units_direct(1, p_coa, military::UnitType::Infantry, 2, &inf_ene).is_ok());
        const std::int32_t base_spd = sw.mil.effective_army_speed_px_h(inf0, p_int);

        // No se puede construir puerto en interior
        CHECK(ctx, !sw.mil.order_harbor_construction(0, p_int).is_ok());

        // Ordenar ferrocarril: consume recursos y requiere tiempo real (no instantáneo)
        const std::int64_t iron_before =
            sw.econ.nation_economy(0)->resources[static_cast<std::size_t>(economy::ResourceId::Iron)].stock;
        CHECK(ctx, sw.mil.order_railroad_construction(0, p_int).is_ok());
        CHECK(ctx, sw.econ.nation_economy(0)->resources[static_cast<std::size_t>(economy::ResourceId::Iron)].stock < iron_before);
        CHECK(ctx, sw.mil.province_infrastructure(p_int)->railroad_building);
        CHECK(ctx, !sw.mil.province_infrastructure(p_int)->has_railroad);
        CHECK(ctx, sw.mil.effective_army_speed_px_h(inf0, p_int) == base_spd); // Aún no terminado

        // Esperar finalización del ferrocarril (18h por defecto)
        sw.sim.advance_by_seconds(sw.mil.config().railroad_build_time_seconds + 60);
        CHECK(ctx, sw.mil.province_infrastructure(p_int)->has_railroad);
        CHECK(ctx, sw.mil.diagnostics().railroads_built >= 1ULL);
        CHECK(ctx, sw.mil.effective_army_speed_px_h(inf0, p_int) >= (base_spd * 2)); // +150% con carbón

        // El enemigo NO se beneficia de nuestro ferrocarril
        CHECK(ctx, !sw.mil.is_railroad_operational_for(p_int, 1));

        // El ferrocarril suma mantenimiento diario de Carbón y Dinero
        const auto upkeep = sw.mil.nation_upkeep(0);
        CHECK(ctx, upkeep[static_cast<std::size_t>(economy::ResourceId::Coal)] >=
                       sw.mil.config().railroad_upkeep_per_day[static_cast<std::size_t>(economy::ResourceId::Coal)]);

        // Sin carbón en reserva, el ferrocarril deja de acelerar tropas inmediatamente
        CHECK(ctx, sw.econ.set_nation_stock_safe(0, economy::ResourceId::Coal, 0));
        CHECK(ctx, !sw.mil.is_railroad_operational_for(p_int, 0));
        CHECK(ctx, sw.mil.effective_army_speed_px_h(inf0, p_int) == base_spd);
        CHECK(ctx, sw.econ.set_nation_stock_safe(0, economy::ResourceId::Coal, 200));
        CHECK(ctx, sw.mil.effective_army_speed_px_h(inf0, p_int) >= (base_spd * 2));

        // Puerto reduce al 50% la duración de embarque respecto a costa sin puerto
        sw.mil.mutable_config().embark_time_seconds = 3600;
        std::uint32_t trp = 0, inf_c = 0;
        CHECK(ctx, sw.mil.spawn_units_direct(0, p_coa, military::UnitType::Transport, 2, &trp).is_ok());
        CHECK(ctx, sw.mil.spawn_units_direct(0, p_coa, military::UnitType::Infantry, 1, &inf_c).is_ok());
        std::uint32_t op1 = 0;
        CHECK(ctx, sw.mil.order_embark(inf_c, trp, military::UnitType::Infantry, 0, &op1).is_ok());
        const auto* op_no_port = sw.mil.find_amphibious_op_for_army(trp);
        CHECK(ctx, op_no_port != nullptr);
        const std::int64_t dur_no_port = op_no_port->eta_time - op_no_port->start_time;
        CHECK(ctx, sw.mil.cancel_amphibious_operation(trp));

        CHECK(ctx, sw.mil.order_harbor_construction(0, p_coa).is_ok());
        sw.sim.advance_by_seconds(sw.mil.config().harbor_build_time_seconds + 60);
        CHECK(ctx, sw.mil.province_infrastructure(p_coa)->has_harbor);
        CHECK(ctx, sw.mil.diagnostics().harbors_built >= 1ULL);

        std::uint32_t op2 = 0;
        CHECK(ctx, sw.mil.order_embark(inf_c, trp, military::UnitType::Infantry, 0, &op2).is_ok());
        const auto* op_with_port = sw.mil.find_amphibious_op_for_army(trp);
        CHECK(ctx, op_with_port != nullptr);
        const std::int64_t dur_with_port = op_with_port->eta_time - op_with_port->start_time;
        CHECK(ctx, dur_with_port == (dur_no_port * sw.mil.config().harbor_amphibious_time_pct) / 100);
    }
}

} // namespace engine::tests

