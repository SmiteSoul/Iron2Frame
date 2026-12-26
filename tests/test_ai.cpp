#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

#include "engine/ai/ai_manager.hpp"
#include "engine/economy/economy_system.hpp"
#include "engine/military/military_system.hpp"
#include "engine/simulation/simulation_manager.hpp"
#include "engine/world/world_generator.hpp"
#include "tests/test_harness.hpp"

namespace engine::tests {

namespace {

struct HeadlessAISandbox {
    world::WorldMap world;
    simulation::SimulationManager sim;
    economy::EconomySystem econ;
    military::MilitarySystem mil;
    ai::AIManager ai;

    bool init(std::uint64_t seed, bool spawn_garrisons = true, std::uint8_t player_nation = 0xFFU) {
        world::GenerationParams gp;
        gp.seed = seed;
        gp.width = 640;
        gp.height = 304;
        if (!world::generate_world(gp, world).is_ok()) {
            return false;
        }
        simulation::SimulationConfig sc;
        sc.start_date = simulation::WorldDate{1914, 1, 1, 0, 0, 0};
        sc.rng_seed = 19140101ULL ^ seed;
        sc.start_paused = false;
        sim.initialize(sc);

        if (!econ.initialize(world, sim).is_ok()) {
            return false;
        }
        if (!mil.initialize(world, sim, econ, military::make_default_military_config(),
                            nullptr, nullptr, spawn_garrisons).is_ok()) {
            return false;
        }
        ai::AIConfig ac;
        return ai.initialize(world, sim, econ, mil, ac, player_nation).is_ok();
    }
};

bool find_any_border_pair(
    const world::WorldMap& w,
    std::uint8_t a,
    std::uint8_t& out_b,
    std::uint16_t& out_pa,
    std::uint16_t& out_pb) noexcept {
    for (const auto& p : w.provinces) {
        if (p.nation_id != a) continue;
        for (const auto& nb : p.neighbors) {
            const std::uint8_t other = w.provinces[nb.province_id].nation_id;
            if (other != a && other < w.nations.size()) {
                out_b = other;
                out_pa = p.id;
                out_pb = nb.province_id;
                return true;
            }
        }
    }
    return false;
}

} // namespace

void test_ai_doctrine_diplomacy_and_fog_of_war(TestContext& ctx) {
    // 1. Doctrina: carga base + importación offline JSON / CSV / KV
    ai::DoctrineManager dm;
    dm.load_builtin_doctrine();
    CHECK(ctx, dm.count() >= 16U);

    const std::size_t json_file_loaded = dm.load_from_file("data/doctrina_iron_front.json");
    CHECK(ctx, json_file_loaded == 4U);
    CHECK(ctx, dm.find_by_id(101) != nullptr);

    const std::string csv_sample =
        "id,category,name,description,source,priority,confidence,score_modifier,rule_key\n"
        "201,Logistics,Reserva de combustible,Conservar reservas de petróleo,Manual,85,90,18,protect_supply_lines\n";
    CHECK(ctx, dm.load_from_csv_text(csv_sample) == 1U);

    const std::string kv_sample =
        "id=202\n"
        "category=Defense\n"
        "name=Guardia en puertos\n"
        "description=No dejar puertos clave sin vigilancia\n"
        "priority=80\n"
        "confidence=88\n"
        "score_modifier=15\n"
        "rule_key=guard_flanks\n"
        "---\n";
    CHECK(ctx, dm.load_from_kv_text(kv_sample) == 1U);

    ai::DoctrineEvalContext dc;
    dc.economic_crisis = true;
    const ai::DoctrineAdvice eco_adv = dm.evaluate_context(ai::DoctrineCategory::Economy, dc);
    CHECK(ctx, eco_adv.matched_count >= 1U);
    CHECK(ctx, eco_adv.total_modifier > 0);
    CHECK(ctx, !eco_adv.primary_principle.empty());

    // 2. Diplomacia: formal vs sorpresa y consecuencias persistentes por traición
    HeadlessAISandbox sb;
    CHECK(ctx, sb.init(8443ULL, false));

    const std::int32_t pop_before = sb.ai.diplomacy().global_popularity(0);
    std::uint32_t prop_id = 0;
    CHECK(ctx, sb.ai.diplomacy().propose_agreement(0, 1, ai::DiplomaticProposalKind::Alliance, "cooperación", &prop_id));
    CHECK(ctx, sb.ai.diplomacy().accept_proposal(prop_id, "acuerdo mutuo"));
    CHECK(ctx, sb.ai.diplomacy().are_allied(0, 1));
    CHECK(ctx, sb.ai.diplomacy().shares_vision(0, 1));

    // Romper alianza con guerra sorpresa hunde confianza y popularidad global
    CHECK(ctx, sb.ai.diplomacy().declare_war(0, 1, false, "ataque sorpresa"));
    CHECK(ctx, sb.ai.diplomacy().is_at_war(0, 1));
    CHECK(ctx, sb.ai.diplomacy().global_popularity(0) < pop_before - 25);
    CHECK(ctx, sb.ai.diplomacy().relation(0, 1).treaties_broken >= 1U);
    CHECK(ctx, sb.ai.diplomacy().relation(0, 1).trust < 30);

    // 3. Niebla de guerra: ejército enemigo en provincia interior no debe verse hasta recon
    std::uint16_t hidden_pid = world::kNoProvince;
    for (const auto& p : sb.world.provinces) {
        if (p.nation_id != 2) continue;
        bool borders_zero = false;
        for (const auto& nb : p.neighbors) {
            if (sb.world.provinces[nb.province_id].nation_id == 0) {
                borders_zero = true;
                break;
            }
        }
        if (!borders_zero) {
            hidden_pid = p.id;
            break;
        }
    }
    if (hidden_pid != world::kNoProvince) {
        CHECK(ctx, sb.mil.spawn_units_direct(2, hidden_pid, military::UnitType::Infantry, 18).is_ok());
        sb.ai.intelligence().refresh_nation_intel(0, sb.sim.current_time());
        const auto* pi_before = sb.ai.intelligence().province_intel(0, hidden_pid);
        CHECK(ctx, pi_before != nullptr);
        CHECK(ctx, pi_before->level == ai::KnowledgeLevel::Unknown);
        CHECK(ctx, pi_before->estimated_units == 0);

        // Tras reconocimiento militar real, la fuerza aparece con confianza alta
        sb.ai.intelligence().inject_recon_report(0, hidden_pid, 90);
        const auto* pi_after = sb.ai.intelligence().province_intel(0, hidden_pid);
        CHECK(ctx, pi_after != nullptr);
        CHECK(ctx, pi_after->level == ai::KnowledgeLevel::Observed);
        CHECK(ctx, pi_after->estimated_units == 18);
    }

    // 4. Operación de espionaje real: descuenta dinero y resuelve por evento
    sb.ai.set_nation_ai_controlled(0, false);
    const std::int64_t money_before = sb.econ.nation_economy(0)->resources[static_cast<std::size_t>(economy::ResourceId::Money)].stock;
    CHECK(ctx, sb.ai.intelligence().launch_espionage_op(0, 2, hidden_pid, ai::EspionageOpType::EconomicIntel).is_ok());
    const std::int64_t money_after = sb.econ.nation_economy(0)->resources[static_cast<std::size_t>(economy::ResourceId::Money)].stock;
    CHECK(ctx, money_after < money_before);
    sb.sim.advance_by_seconds(simulation::kSecondsPerDay * 2);
    CHECK(ctx, sb.ai.intelligence().ops_launched() >= 1ULL);
    CHECK(ctx, sb.ai.intelligence().active_ops_count(0) == 0U);
}

void test_ai_twelve_strategic_scenarios(TestContext& ctx) {
    // Escenario 1: Nación económicamente débil que frena reclutamiento y prioriza recuperación
    {
        HeadlessAISandbox sb;
        CHECK(ctx, sb.init(8443ULL, false));
        sb.econ.set_nation_stock_safe(0, economy::ResourceId::Money, 20);
        sb.econ.set_nation_stock_safe(0, economy::ResourceId::Food, 25);
        sb.ai.run_strategic_eval_now(0);
        sb.ai.run_economic_eval_now(0);
        const auto* na = sb.ai.nation_ai(0);
        CHECK(ctx, na != nullptr);
        CHECK(ctx, na->last_econ_plan.in_crisis);
        CHECK(ctx, !na->last_econ_plan.allow_recruitment);
        CHECK(ctx, na->units_recruited == 0);
        CHECK(ctx, na->goals.primary_goal() != nullptr);
        CHECK(ctx, na->goals.primary_goal()->type == ai::GoalType::AvoidEconomicCrisis);
    }

    // Escenario 2: Nación amenazada por vecino militarmente superior
    {
        HeadlessAISandbox sb;
        CHECK(ctx, sb.init(8443ULL, false));
        std::uint8_t other = 1;
        std::uint16_t pa = world::kNoProvince, pb = world::kNoProvince;
        CHECK(ctx, find_any_border_pair(sb.world, 0, other, pa, pb));
        CHECK(ctx, sb.mil.spawn_units_direct(0, pa, military::UnitType::Infantry, 3).is_ok());
        CHECK(ctx, sb.mil.spawn_units_direct(other, pb, military::UnitType::Infantry, 22).is_ok());
        sb.ai.diplomacy().set_relation_direct(0, other, ai::DiplomaticState::War, -80, 10);
        sb.ai.set_nation_personality(0, ai::PersonalityType::Defensive);
        sb.ai.run_strategic_eval_now(0);
        const auto* na = sb.ai.nation_ai(0);
        CHECK(ctx, na->threats.last_report().total_threat_score >= 55);
        CHECK(ctx, na->threats.last_report().power_ratio_pct < 60);
    }

    // Escenario 3: Nación con fronteras extensas que distribuye / refuerza su frontera vulnerable
    {
        HeadlessAISandbox sb;
        CHECK(ctx, sb.init(8443ULL, false));
        std::uint8_t other = 1;
        std::uint16_t pa = world::kNoProvince, pb = world::kNoProvince;
        CHECK(ctx, find_any_border_pair(sb.world, 0, other, pa, pb));
        // Buscar una provincia interior propia para reforzar pa
        std::uint16_t rear = pa;
        for (const auto& p : sb.world.provinces) {
            if (p.nation_id == 0 && p.id != pa) { rear = p.id; break; }
        }
        CHECK(ctx, sb.mil.spawn_units_direct(other, pb, military::UnitType::Infantry, 14).is_ok());
        CHECK(ctx, sb.mil.spawn_units_direct(0, rear, military::UnitType::Infantry, 10).is_ok());
        sb.ai.diplomacy().set_relation_direct(0, other, ai::DiplomaticState::War, -60, 20);
        sb.ai.run_military_eval_now(0);
        CHECK(ctx, sb.ai.nation_ai(0)->planner.active_count() >= 1U);
    }

    // Escenario 4: Nación con superioridad militar que evalúa y lanza una ofensiva
    {
        HeadlessAISandbox sb;
        CHECK(ctx, sb.init(8443ULL, false));
        std::uint8_t other = 1;
        std::uint16_t pa = world::kNoProvince, pb = world::kNoProvince;
        CHECK(ctx, find_any_border_pair(sb.world, 0, other, pa, pb));
        CHECK(ctx, sb.mil.spawn_units_direct(0, pa, military::UnitType::Infantry, 20).is_ok());
        CHECK(ctx, sb.mil.spawn_units_direct(other, pb, military::UnitType::Infantry, 4).is_ok());
        sb.ai.set_nation_personality(0, ai::PersonalityType::Expansionist);
        sb.ai.diplomacy().set_relation_direct(0, other, ai::DiplomaticState::War, -75, 10);
        sb.ai.run_military_eval_now(0);
        bool has_offensive = false;
        for (const auto& c : sb.ai.nation_ai(0)->planner.campaigns()) {
            if (c.kind == ai::CampaignKind::ProvinceOffensive) has_offensive = true;
        }
        CHECK(ctx, has_offensive);
        CHECK(ctx, sb.mil.diagnostics().moves_ordered >= 1ULL);
    }

    // Escenario 5: Nación en dos frentes que prioriza evitar/aliviar el doble frente
    {
        HeadlessAISandbox sb;
        CHECK(ctx, sb.init(8443ULL, false));
        sb.ai.diplomacy().set_relation_direct(0, 1, ai::DiplomaticState::War, -70, 15);
        sb.ai.diplomacy().set_relation_direct(0, 2, ai::DiplomaticState::War, -70, 15);
        sb.ai.run_strategic_eval_now(0);
        sb.ai.run_diplomatic_eval_now(0);
        CHECK(ctx, sb.ai.nation_ai(0)->threats.last_report().two_front_risk);
        bool has_peace_prop = false;
        for (const auto& pr : sb.ai.diplomacy().proposals()) {
            if (pr.from_nation == 0 && pr.kind == ai::DiplomaticProposalKind::Peace) has_peace_prop = true;
        }
        CHECK(ctx, has_peace_prop);
    }

    // Escenario 6: Nación que necesita recursos estratégicos detecta recurso escaso
    {
        HeadlessAISandbox sb;
        CHECK(ctx, sb.init(8443ULL, false));
        sb.econ.set_nation_stock_safe(0, economy::ResourceId::Oil, 2);
        sb.econ.set_nation_stock_safe(0, economy::ResourceId::Food, 200);
        sb.ai.run_strategic_eval_now(0);
        const auto* na = sb.ai.nation_ai(0);
        CHECK(ctx, na->last_econ_plan.deficit_oil);
        bool has_res_goal = false;
        for (const auto& g : na->goals.goals()) {
            if (g.type == ai::GoalType::SecureScarceResource) has_res_goal = true;
        }
        CHECK(ctx, has_res_goal);
    }

    // Escenario 7: Dos naciones con enemigo común forman acuerdo / alianza
    {
        HeadlessAISandbox sb;
        CHECK(ctx, sb.init(8443ULL, false));
        sb.ai.set_nation_personality(0, ai::PersonalityType::Diplomatic);
        sb.ai.set_nation_personality(1, ai::PersonalityType::Diplomatic);
        sb.ai.diplomacy().set_relation_direct(0, 2, ai::DiplomaticState::War, -70, 10);
        sb.ai.diplomacy().set_relation_direct(1, 2, ai::DiplomaticState::War, -70, 10);
        sb.ai.diplomacy().adjust_opinion_and_trust(0, 1, 30, 20);
        sb.ai.run_diplomatic_eval_now(0);
        sb.ai.run_diplomatic_eval_now(1);
        CHECK(ctx, sb.ai.diplomacy().has_non_aggression(0, 1) || sb.ai.diplomacy().are_allied(0, 1));
    }

    // Escenario 8: Dos naciones vecinas incompatibles declaran guerra formal si hay ventaja
    {
        HeadlessAISandbox sb;
        CHECK(ctx, sb.init(8443ULL, false));
        std::uint8_t other = 1;
        std::uint16_t pa = world::kNoProvince, pb = world::kNoProvince;
        CHECK(ctx, find_any_border_pair(sb.world, 0, other, pa, pb));
        CHECK(ctx, sb.mil.spawn_units_direct(0, pa, military::UnitType::Infantry, 22).is_ok());
        CHECK(ctx, sb.mil.spawn_units_direct(other, pb, military::UnitType::Infantry, 4).is_ok());
        sb.ai.set_nation_personality(0, ai::PersonalityType::Expansionist);
        sb.ai.diplomacy().adjust_opinion_and_trust(0, other, -40, -20);
        sb.ai.run_diplomatic_eval_now(0);
        CHECK(ctx, sb.ai.diplomacy().is_at_war(0, other));
        CHECK(ctx, !sb.ai.diplomacy().relation(0, other).last_war_was_surprise);
    }

    // Escenario 9: Invasión marítima anfibia validada estrictamente sobre NavalGraph
    {
        HeadlessAISandbox sb;
        CHECK(ctx, sb.init(8443ULL, false));
        std::uint16_t src_port = world::kNoProvince;
        std::uint16_t dst_port = world::kNoProvince;
        std::uint8_t dst_nation = world::kNoNation;

        for (const auto& p : sb.world.provinces) {
            if (!p.is_coastal) continue;
            const std::uint32_t port = sb.mil.naval_graph().primary_port_for_province(p.id);
            if (port == military::kInvalidNavalNode) continue;
            if (p.nation_id == 0 && src_port == world::kNoProvince) {
                src_port = p.id;
            }
        }
        if (src_port != world::kNoProvince) {
            std::uint32_t fleet_id = 0;
            CHECK(ctx, sb.mil.spawn_units_direct(0, src_port, military::UnitType::Transport, 2, &fleet_id).is_ok());
            CHECK(ctx, sb.mil.spawn_units_direct(0, src_port, military::UnitType::Infantry, 5).is_ok());
            for (const auto& p : sb.world.provinces) {
                if (!p.is_coastal || p.nation_id == 0) continue;
                std::vector<std::uint32_t> nroute;
                float dist = 0.0f;
                std::int64_t secs = 0;
                if (sb.mil.find_naval_route_to_province(fleet_id, p.id, nroute, dist, secs).is_ok() &&
                    !nroute.empty() && sb.mil.naval_graph().validate_path(nroute)) {
                    dst_port = p.id;
                    dst_nation = p.nation_id;
                    break;
                }
            }
            if (dst_port != world::kNoProvince) {
                sb.ai.diplomacy().set_relation_direct(0, dst_nation, ai::DiplomaticState::War, -80, 10);
                sb.ai.run_military_eval_now(0);
                CHECK(ctx, sb.ai.diagnostics().amphibious_ops_planned >= 1ULL);
                // Avanzar embarque y confirmar que la ruta naval es pura agua sin tierra
                sb.sim.advance_by_seconds(simulation::kSecondsPerHour * 2);
                const auto* fl = sb.mil.find_army(fleet_id);
                CHECK(ctx, fl != nullptr && fl->is_carrying_troops());
                for (const auto& c : sb.ai.nation_ai(0)->planner.campaigns()) {
                    if (c.is_amphibious) {
                        CHECK(ctx, sb.mil.naval_graph().validate_path(c.naval_route));
                    }
                }
            }
        }
    }

    // Escenario 10: Defensa costera ante amenaza naval enemiga
    {
        HeadlessAISandbox sb;
        CHECK(ctx, sb.init(8443ULL, false));
        std::uint16_t enemy_port = world::kNoProvince;
        std::uint8_t enemy_nid = 1;
        for (const auto& p : sb.world.provinces) {
            if (p.is_coastal && p.nation_id != 0 &&
                sb.mil.naval_graph().primary_port_for_province(p.id) != military::kInvalidNavalNode) {
                enemy_port = p.id;
                enemy_nid = p.nation_id;
                break;
            }
        }
        if (enemy_port != world::kNoProvince) {
            CHECK(ctx, sb.mil.spawn_units_direct(enemy_nid, enemy_port, military::UnitType::Transport, 2).is_ok());
            sb.ai.diplomacy().set_relation_direct(0, enemy_nid, ai::DiplomaticState::War, -80, 10);
            sb.ai.intelligence().inject_recon_report(0, enemy_port, 90);
            sb.ai.run_strategic_eval_now(0);
            CHECK(ctx, sb.ai.nation_ai(0)->threats.last_report().coastal_landing_threat);
        }
    }

    // Escenario 11: Retirada táctica tras desventaja severa
    {
        HeadlessAISandbox sb;
        CHECK(ctx, sb.init(8443ULL, false));
        std::uint8_t other = 1;
        std::uint16_t pa = world::kNoProvince, pb = world::kNoProvince;
        CHECK(ctx, find_any_border_pair(sb.world, 0, other, pa, pb));
        std::uint32_t small_id = 0;
        CHECK(ctx, sb.mil.spawn_units_direct(0, pa, military::UnitType::Infantry, 3, &small_id).is_ok());
        CHECK(ctx, sb.mil.spawn_units_direct(other, pb, military::UnitType::Infantry, 24).is_ok());
        sb.ai.diplomacy().set_relation_direct(0, other, ai::DiplomaticState::War, -80, 10);
        // Ordenar ataque suicida para iniciar batalla y verificar que la IA táctica ordena retirada
        CHECK(ctx, sb.mil.issue_move_order(small_id, pb).is_ok());
        for (int h = 0; h < 60; ++h) {
            sb.sim.advance_by_seconds(simulation::kSecondsPerHour);
            sb.ai.run_tactical_eval_now(0);
            const auto* a = sb.mil.find_army(small_id);
            if (sb.ai.nation_ai(0)->retreats_ordered >= 1 || a == nullptr ||
                a->state == military::OperationalState::Retreating) {
                break;
            }
        }
        CHECK(ctx, sb.ai.nation_ai(0)->retreats_ordered >= 1 ||
                   sb.mil.find_army(small_id) == nullptr ||
                   sb.mil.find_army(small_id)->state == military::OperationalState::Retreating);
    }

    // Escenario 12: Partida completa determinista de 10 días entre las 6 naciones IA
    {
        HeadlessAISandbox a;
        HeadlessAISandbox b;
        CHECK(ctx, a.init(8443ULL, true, 0xFFU));
        CHECK(ctx, b.init(8443ULL, true, 0xFFU));

        // Provocar un foco inicial de tensión para observar guerra, economía, espionaje y diplomacia
        a.ai.diplomacy().adjust_opinion_and_trust(1, 2, -50, -25);
        b.ai.diplomacy().adjust_opinion_and_trust(1, 2, -50, -25);

        const auto t0 = std::chrono::steady_clock::now();
        a.sim.advance_by_seconds(simulation::kSecondsPerDay * 10);
        const auto t1 = std::chrono::steady_clock::now();
        b.sim.advance_by_seconds(simulation::kSecondsPerDay * 10);

        const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        std::printf("  [AI Bench] 6 naciones IA / 10 días: %.2f ms (ticks=%llu, dec=%llu, esp=%llu)\n",
                    ms,
                    static_cast<unsigned long long>(a.ai.diagnostics().eval_ticks_total),
                    static_cast<unsigned long long>(a.ai.diagnostics().decisions_recorded),
                    static_cast<unsigned long long>(a.ai.intelligence().ops_launched()));

        // Determinismo bit a bit entre dos ejecuciones idénticas
        CHECK(ctx, a.ai.compute_checksum() == b.ai.compute_checksum());
        CHECK(ctx, a.econ.compute_checksum() == b.econ.compute_checksum());
        CHECK(ctx, a.mil.compute_checksum() == b.mil.compute_checksum());

        // Evaluar las 6 naciones: vivas, con decisiones justificadas y sin errores masivos
        std::int32_t alive_count = 0;
        std::int32_t total_decisions = 0;
        for (std::uint8_t n = 0; n < a.world.nations.size(); ++n) {
            const auto ev = a.ai.evaluate_nation_metrics(n);
            if (ev.alive) ++alive_count;
            total_decisions += ev.decisions_made;
            CHECK(ctx, ev.planning_errors <= 2);
        }
        CHECK(ctx, alive_count == 6);
        CHECK(ctx, total_decisions >= 18);
        CHECK(ctx, a.ai.diagnostics().eval_ticks_total >= 100ULL);
    }

    // Escenario 13: Cruce de frontera neutral con DiplomaticSystem real (guerra sorpresa y penalización de confianza)
    {
        HeadlessAISandbox sb;
        CHECK(ctx, sb.init(8443ULL, false, 0x00U));
        std::uint8_t victim = 1;
        std::uint16_t pa = world::kNoProvince, pb = world::kNoProvince;
        CHECK(ctx, find_any_border_pair(sb.world, 0, victim, pa, pb));
        CHECK(ctx, !sb.ai.diplomacy().is_at_war(0, victim));
        CHECK(ctx, !sb.mil.can_nation_transit(0, victim));

        const std::int32_t pop_before = sb.ai.diplomacy().global_popularity(0);
        const std::int32_t trust_before = sb.ai.diplomacy().relation(0, victim).trust;
        std::uint32_t aid = 0;
        CHECK(ctx, sb.mil.spawn_units_direct(0, pa, military::UnitType::Infantry, 6, &aid).is_ok());
        CHECK(ctx, sb.mil.issue_move_order(aid, pb).is_ok());
        sb.sim.advance_by_seconds(simulation::kSecondsPerDay * 2);

        CHECK(ctx, sb.ai.diplomacy().is_at_war(0, victim));
        CHECK(ctx, sb.ai.diplomacy().relation(0, victim).last_war_was_surprise);
        CHECK(ctx, sb.ai.diplomacy().global_popularity(0) < pop_before);
        CHECK(ctx, sb.ai.diplomacy().relation(0, victim).trust < trust_before);
        CHECK(ctx, sb.mil.diagnostics().neutral_trespass_wars >= 1ULL);
    }
}

} // namespace engine::tests
