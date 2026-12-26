#include "engine/ai/ai_manager.hpp"

#include <algorithm>
#include <chrono>

namespace engine::ai {

void AIManager::reset() noexcept {
    if (mil_ != nullptr) {
        mil_->set_hostility_predicate(nullptr, nullptr);
        mil_->set_transit_predicate(nullptr, nullptr);
        mil_->set_neutral_trespass_callback(nullptr, nullptr);
    }
    doctrine_.clear();
    diplomacy_.reset();
    intelligence_.reset();
    nations_.clear();
    world_ = nullptr;
    sim_ = nullptr;
    econ_ = nullptr;
    mil_ = nullptr;
    diagnostics_ = {};
    initialized_ = false;
}

core::Error AIManager::initialize(
    world::WorldMap& world,
    simulation::SimulationManager& sim,
    economy::EconomySystem& econ,
    military::MilitarySystem& mil,
    const AIConfig& config,
    std::uint8_t player_nation_id) noexcept {
    reset();
    world_ = &world;
    sim_ = &sim;
    econ_ = &econ;
    mil_ = &mil;
    config_ = config;

    doctrine_.load_builtin_doctrine();
    diplomacy_.initialize(world, sim, config_);
    intelligence_.initialize(world, sim, econ, mil, diplomacy_, config_);

    if (config_.enforce_diplomacy_in_military) {
        mil_->set_hostility_predicate(&DiplomaticSystem::hostility_predicate, &diplomacy_);
        mil_->set_transit_predicate(&DiplomaticSystem::transit_predicate, &diplomacy_);
        mil_->set_neutral_trespass_callback(&DiplomaticSystem::neutral_trespass_callback, &diplomacy_);
    }

    const std::size_t n_count = std::min(world.nations.size(), kMaxAINations);
    nations_.resize(n_count);
    for (std::size_t i = 0; i < n_count; ++i) {
        NationAI& na = nations_[i];
        na.nation_id = static_cast<std::uint8_t>(i);
        na.ai_controlled = (static_cast<std::uint8_t>(i) != player_nation_id);
        na.initial_provinces = static_cast<std::int32_t>(world.nations[i].provinces.size());
        na.goals.reset();
        na.decisions.reset();
        na.planner.reset();
        na.last_battle_count_seen = static_cast<std::int32_t>(mil_->battle_report_count());
        na.last_territory_count_seen = static_cast<std::int32_t>(mil_->territory_history_count());
        na.last_eval_time = sim.current_time();
    }

    assign_default_personalities();

    if (!sim_->scheduler().register_subsystem(this)) {
        return core::Error::make(core::ErrorCode::InvalidState, "No se pudo registrar AIManager");
    }

    schedule_initial_events(sim.current_time());
    initialized_ = true;
    diagnostics_.ai_checksum = compute_checksum();
    return core::Error::ok();
}

void AIManager::assign_default_personalities() noexcept {
    static constexpr std::array<PersonalityType, 7> kDefaults = {
        PersonalityType::Balanced,
        PersonalityType::Expansionist,
        PersonalityType::Defensive,
        PersonalityType::Industrial,
        PersonalityType::Diplomatic,
        PersonalityType::Militarist,
        PersonalityType::Opportunist
    };
    for (std::size_t i = 0; i < nations_.size(); ++i) {
        nations_[i].personality.set_profile(kDefaults[i % kDefaults.size()]);
    }
}

void AIManager::schedule_initial_events(simulation::WorldTime now) {
    (void)now;
    // Escalonamiento por nación para repartir carga en CPU mononúcleo de 1.6 GHz.
    for (std::size_t i = 0; i < nations_.size(); ++i) {
        const std::int64_t offset = static_cast<std::int64_t>(i) * 1800LL; // 30 min entre naciones
        sim_->schedule_in(config_.tactical_interval_seconds + offset, kAITacticalEvalEvent,
                          kAISubsystemId, 5, static_cast<std::uint64_t>(i), 0, "IA táctica");
        sim_->schedule_in(config_.military_interval_seconds + offset, kAIMilitaryEvalEvent,
                          kAISubsystemId, 4, static_cast<std::uint64_t>(i), 0, "IA militar");
        sim_->schedule_in(config_.economic_interval_seconds + offset, kAIEconomicEvalEvent,
                          kAISubsystemId, 3, static_cast<std::uint64_t>(i), 0, "IA económica");
        sim_->schedule_in(config_.diplomatic_interval_seconds + offset + 900LL, kAIDiplomaticEvalEvent,
                          kAISubsystemId, 2, static_cast<std::uint64_t>(i), 0, "IA diplomática");
        sim_->schedule_in(config_.intel_interval_seconds + offset + 600LL, kAIIntelEvalEvent,
                          kAISubsystemId, 2, static_cast<std::uint64_t>(i), 0, "IA inteligencia");
        sim_->schedule_in(config_.strategic_interval_seconds + offset, kAIStrategicEvalEvent,
                          kAISubsystemId, 1, static_cast<std::uint64_t>(i), 0, "IA estratégica");
    }
}

AIContext AIManager::make_context(std::uint8_t nation_id, simulation::WorldTime now) noexcept {
    AIContext ctx;
    ctx.nation_id = nation_id;
    ctx.world = world_;
    ctx.sim = sim_;
    ctx.econ = econ_;
    ctx.mil = mil_;
    ctx.diplo = &diplomacy_;
    ctx.intel = &intelligence_;
    ctx.doctrine = &doctrine_;
    ctx.config = &config_;
    ctx.now = now;
    return ctx;
}

void AIManager::on_simulation_event(
    const simulation::SimulationEvent& event,
    const simulation::SimulationTick& tick) {
    if (!initialized_ || world_ == nullptr || sim_ == nullptr) return;
    const auto t0 = std::chrono::steady_clock::now();

    if (event.type == kAIEspionageCompleteEvent) {
        intelligence_.handle_espionage_event(event, tick.world_time);
        diagnostics_.espionage_ops_launched = intelligence_.ops_launched();
        diagnostics_.espionage_ops_succeeded = intelligence_.ops_succeeded();
        diagnostics_.espionage_ops_detected = intelligence_.ops_detected();
        return;
    }

    const auto nid = static_cast<std::uint8_t>(event.payload_a);
    if (nid >= nations_.size()) return;

    if (event.type == kAITacticalEvalEvent) {
        intelligence_.refresh_nation_intel(nid, tick.world_time);
        if (nations_[nid].ai_controlled) {
            run_tactical_eval_now(nid);
        }
        sim_->schedule_in(config_.tactical_interval_seconds, kAITacticalEvalEvent,
                          kAISubsystemId, 5, static_cast<std::uint64_t>(nid), 0, "IA táctica");
    } else if (event.type == kAIMilitaryEvalEvent) {
        if (nations_[nid].ai_controlled) {
            run_military_eval_now(nid);
        }
        sim_->schedule_in(config_.military_interval_seconds, kAIMilitaryEvalEvent,
                          kAISubsystemId, 4, static_cast<std::uint64_t>(nid), 0, "IA militar");
    } else if (event.type == kAIEconomicEvalEvent) {
        if (nations_[nid].ai_controlled) {
            run_economic_eval_now(nid);
        }
        sim_->schedule_in(config_.economic_interval_seconds, kAIEconomicEvalEvent,
                          kAISubsystemId, 3, static_cast<std::uint64_t>(nid), 0, "IA económica");
    } else if (event.type == kAIDiplomaticEvalEvent) {
        diplomacy_.refresh_borders_and_proposals(*world_, tick.world_time);
        if (nations_[nid].ai_controlled) {
            run_diplomatic_eval_now(nid);
        }
        sim_->schedule_in(config_.diplomatic_interval_seconds, kAIDiplomaticEvalEvent,
                          kAISubsystemId, 2, static_cast<std::uint64_t>(nid), 0, "IA diplomática");
    } else if (event.type == kAIIntelEvalEvent) {
        intelligence_.refresh_nation_intel(nid, tick.world_time);
        if (nations_[nid].ai_controlled) {
            run_intel_eval_now(nid);
        }
        sim_->schedule_in(config_.intel_interval_seconds, kAIIntelEvalEvent,
                          kAISubsystemId, 2, static_cast<std::uint64_t>(nid), 0, "IA inteligencia");
    } else if (event.type == kAIStrategicEvalEvent) {
        if (nations_[nid].ai_controlled) {
            run_strategic_eval_now(nid);
        }
        sim_->schedule_in(config_.strategic_interval_seconds, kAIStrategicEvalEvent,
                          kAISubsystemId, 1, static_cast<std::uint64_t>(nid), 0, "IA estratégica");
    }

    const auto t1 = std::chrono::steady_clock::now();
    diagnostics_.eval_ticks_total += 1ULL;
    diagnostics_.last_eval_us = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(t1 - t0).count());
    diagnostics_.diplomatic_events = diplomacy_.event_count();
    diagnostics_.ai_checksum = compute_checksum();
}

void AIManager::set_nation_ai_controlled(std::uint8_t nation_id, bool controlled) noexcept {
    if (nation_id < nations_.size()) {
        nations_[nation_id].ai_controlled = controlled;
    }
}

bool AIManager::is_nation_ai_controlled(std::uint8_t nation_id) const noexcept {
    if (nation_id >= nations_.size()) return false;
    return nations_[nation_id].ai_controlled;
}

void AIManager::set_nation_personality(std::uint8_t nation_id, PersonalityType type) noexcept {
    if (nation_id < nations_.size()) {
        nations_[nation_id].personality.set_profile(type);
    }
}

void AIManager::run_strategic_eval_now(std::uint8_t nation_id) {
    if (!initialized_ || nation_id >= nations_.size()) return;
    NationAI& na = nations_[nation_id];
    const simulation::WorldTime now = sim_->current_time();
    intelligence_.refresh_nation_intel(nation_id, now);
    const AIContext ctx = make_context(nation_id, now);
    const std::size_t before = na.decisions.count();
    na.strategic_ai.evaluate(ctx, na.personality, na.goals, na.threats, na.econ_ai, na.planner, na.decisions);
    na.last_econ_plan = na.econ_ai.last_plan();
    if (na.decisions.count() > before) ++na.decisions_made;
    na.last_eval_time = now;
    diagnostics_.decisions_recorded += (na.decisions.count() > before) ? 1ULL : 0ULL;
}

void AIManager::run_economic_eval_now(std::uint8_t nation_id) {
    if (!initialized_ || nation_id >= nations_.size()) return;
    NationAI& na = nations_[nation_id];
    const simulation::WorldTime now = sim_->current_time();
    const AIContext ctx = make_context(nation_id, now);
    na.last_econ_plan = na.econ_ai.analyze(ctx);
    const ThreatReport tr = na.threats.evaluate(ctx);
    const std::size_t before = na.decisions.count();
    na.econ_ai.execute(ctx, na.personality.weights(), na.last_econ_plan, tr, na.decisions,
                       na.units_recruited, na.planning_errors);
    if (na.decisions.count() > before) {
        ++na.decisions_made;
        ++diagnostics_.decisions_recorded;
    }
    na.last_eval_time = now;
}

void AIManager::run_military_eval_now(std::uint8_t nation_id) {
    if (!initialized_ || nation_id >= nations_.size()) return;
    NationAI& na = nations_[nation_id];
    const simulation::WorldTime now = sim_->current_time();
    intelligence_.refresh_nation_intel(nation_id, now);
    const AIContext ctx = make_context(nation_id, now);
    na.last_econ_plan = na.econ_ai.analyze(ctx);
    const ThreatReport tr = na.threats.evaluate(ctx);
    std::int32_t amph = 0;
    const std::size_t before = na.decisions.count();
    const std::int32_t c_before = na.planner.campaigns_created();
    const std::int32_t x_before = na.planner.campaigns_cancelled();
    na.military_ai.execute(ctx, na.personality.weights(), na.last_econ_plan, tr,
                           na.planner, na.logistics_ai, na.decisions, amph, na.planning_errors);
    diagnostics_.amphibious_ops_planned += static_cast<std::uint64_t>(amph);
    diagnostics_.campaigns_created += static_cast<std::uint64_t>(std::max(0, na.planner.campaigns_created() - c_before));
    diagnostics_.campaigns_cancelled += static_cast<std::uint64_t>(std::max(0, na.planner.campaigns_cancelled() - x_before));
    if (na.decisions.count() > before) {
        ++na.decisions_made;
        ++diagnostics_.decisions_recorded;
    }
    na.last_eval_time = now;
}

void AIManager::run_tactical_eval_now(std::uint8_t nation_id) {
    if (!initialized_ || nation_id >= nations_.size()) return;
    NationAI& na = nations_[nation_id];
    const simulation::WorldTime now = sim_->current_time();
    intelligence_.refresh_nation_intel(nation_id, now);
    const AIContext ctx = make_context(nation_id, now);
    const ThreatReport tr = na.threats.evaluate(ctx);
    const std::size_t before = na.decisions.count();
    na.tactical_ai.execute(ctx, tr, na.decisions, na.retreats_ordered, na.planning_errors);
    if (na.decisions.count() > before) {
        ++na.decisions_made;
        ++diagnostics_.decisions_recorded;
    }
    na.last_eval_time = now;
}

void AIManager::run_diplomatic_eval_now(std::uint8_t nation_id) {
    if (!initialized_ || nation_id >= nations_.size()) return;
    NationAI& na = nations_[nation_id];
    const simulation::WorldTime now = sim_->current_time();
    diplomacy_.refresh_borders_and_proposals(*world_, now);
    const AIContext ctx = make_context(nation_id, now);
    na.last_econ_plan = na.econ_ai.analyze(ctx);
    const ThreatReport tr = na.threats.evaluate(ctx);
    const std::size_t before = na.decisions.count();
    na.diplomatic_ai.execute(ctx, na.personality.weights(), na.last_econ_plan, tr,
                             na.decisions, na.diplomatic_actions);
    if (na.decisions.count() > before) {
        ++na.decisions_made;
        ++diagnostics_.decisions_recorded;
    }
    diagnostics_.diplomatic_events = diplomacy_.event_count();
    na.last_eval_time = now;
}

void AIManager::run_intel_eval_now(std::uint8_t nation_id) {
    if (!initialized_ || nation_id >= nations_.size()) return;
    NationAI& na = nations_[nation_id];
    const simulation::WorldTime now = sim_->current_time();
    intelligence_.refresh_nation_intel(nation_id, now);
    const AIContext ctx = make_context(nation_id, now);
    na.last_econ_plan = na.econ_ai.analyze(ctx);
    const ThreatReport tr = na.threats.evaluate(ctx);
    const std::size_t before = na.decisions.count();
    na.intel_ai.execute(ctx, na.personality.weights(), na.last_econ_plan, tr,
                        na.decisions, na.espionage_ops_run);
    if (na.decisions.count() > before) {
        ++na.decisions_made;
        ++diagnostics_.decisions_recorded;
    }
    diagnostics_.espionage_ops_launched = intelligence_.ops_launched();
    na.last_eval_time = now;
}

const NationAI* AIManager::nation_ai(std::uint8_t nation_id) const noexcept {
    if (nation_id >= nations_.size()) return nullptr;
    return &nations_[nation_id];
}

NationAI* AIManager::nation_ai_mut(std::uint8_t nation_id) noexcept {
    if (nation_id >= nations_.size()) return nullptr;
    return &nations_[nation_id];
}

NationEvaluation AIManager::evaluate_nation_metrics(std::uint8_t nation_id) const noexcept {
    NationEvaluation ev;
    if (world_ == nullptr || econ_ == nullptr || mil_ == nullptr || nation_id >= nations_.size()) {
        return ev;
    }
    const NationAI& na = nations_[nation_id];
    ev.nation_id = nation_id;
    for (const world::Province& p : world_->provinces) {
        if (p.nation_id == nation_id) ++ev.province_count;
    }
    ev.alive = (ev.province_count > 0);
    for (const military::Army& a : mil_->armies()) {
        if (a.is_alive() && a.owner_nation == nation_id) {
            ev.total_units += a.total_quantity();
            ev.total_strength += mil_->evaluate_army_strength(a.id, false, a.location_province).effective_defense;
        }
    }
    if (const auto* ne = econ_->nation_economy(nation_id)) {
        ev.money_stock = ne->resources[static_cast<std::size_t>(economy::ResourceId::Money)].stock;
        ev.food_stock = ne->resources[static_cast<std::size_t>(economy::ResourceId::Food)].stock;
        ev.econ_balance = ne->balance;
        for (const auto& r : ne->resources) {
            ev.shortage_cycles += static_cast<std::int32_t>(r.shortage_count);
        }
    }
    ev.decisions_made = na.decisions_made;
    ev.units_recruited = na.units_recruited;
    ev.campaigns_launched = na.planner.campaigns_created();
    ev.campaigns_cancelled = na.planner.campaigns_cancelled();
    ev.diplomatic_actions = na.diplomatic_actions;
    ev.espionage_ops_run = na.espionage_ops_run;
    ev.retreats_ordered = na.retreats_ordered;
    ev.planning_errors = na.planning_errors;
    ev.territories_gained = std::max(0, ev.province_count - na.initial_provinces);
    ev.territories_lost = std::max(0, na.initial_provinces - ev.province_count);
    ev.global_popularity = diplomacy_.global_popularity(nation_id);
    ev.composite_score = ev.province_count * 40 + ev.total_strength +
                         static_cast<std::int32_t>(ev.money_stock / 20) +
                         ev.global_popularity - ev.shortage_cycles * 15 - ev.planning_errors * 10;
    return ev;
}

std::uint64_t AIManager::compute_checksum() const noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    auto mix = [&](std::uint64_t v) {
        h ^= v;
        h *= 1099511628211ULL;
    };
    mix(doctrine_.compute_checksum());
    mix(diplomacy_.compute_checksum());
    mix(intelligence_.compute_checksum());
    mix(nations_.size());
    for (const NationAI& na : nations_) {
        mix(static_cast<std::uint64_t>(na.personality.profile()));
        mix(static_cast<std::uint64_t>(na.decisions_made));
        mix(static_cast<std::uint64_t>(na.units_recruited));
        mix(static_cast<std::uint64_t>(na.planner.campaigns_created()));
        mix(static_cast<std::uint64_t>(na.diplomatic_actions));
    }
    return h;
}

} // namespace engine::ai
