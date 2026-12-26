#include "engine/ai/intelligence_system.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdio>

namespace engine::ai {

namespace {

std::int32_t clamp_i32(std::int32_t v, std::int32_t lo, std::int32_t hi) noexcept {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

std::uint32_t hash_u32(std::uint32_t x) noexcept {
    x ^= x >> 16;
    x *= 0x7feb352dU;
    x ^= x >> 15;
    x *= 0x846ca68bU;
    x ^= x >> 16;
    return x;
}

} // namespace

void IntelligenceSystem::reset() noexcept {
    world_ = nullptr;
    sim_ = nullptr;
    econ_ = nullptr;
    mil_ = nullptr;
    diplo_ = nullptr;
    views_.clear();
    active_ops_.clear();
    next_op_id_ = 1U;
    log_head_ = 0;
    log_count_ = 0;
    ops_launched_ = 0;
    ops_succeeded_ = 0;
    ops_detected_ = 0;
}

void IntelligenceSystem::initialize(
    const world::WorldMap& world,
    simulation::SimulationManager& sim,
    economy::EconomySystem& econ,
    military::MilitarySystem& mil,
    DiplomaticSystem& diplo,
    const AIConfig& config) noexcept {
    reset();
    world_ = &world;
    sim_ = &sim;
    econ_ = &econ;
    mil_ = &mil;
    diplo_ = &diplo;
    config_ = config;

    const std::size_t n_count = std::min(world.nations.size(), kMaxAINations);
    views_.resize(n_count);
    for (std::size_t i = 0; i < n_count; ++i) {
        NationIntelView& v = views_[i];
        v.nation_id = static_cast<std::uint8_t>(i);
        v.provinces.resize(world.provinces.size());
        for (std::size_t p = 0; p < world.provinces.size(); ++p) {
            v.provinces[p].province_id = static_cast<std::uint16_t>(p);
            // La propiedad territorial básica (mapa político) sí es pública; las fuerzas no.
            v.provinces[p].observed_owner = world.provinces[p].nation_id;
            v.provinces[p].level = KnowledgeLevel::Unknown;
            v.provinces[p].confidence_pct = 0;
        }
        for (std::size_t j = 0; j < n_count; ++j) {
            v.nations[j].nation_id = static_cast<std::uint8_t>(j);
            v.nations[j].level = (i == j) ? KnowledgeLevel::Exact : KnowledgeLevel::Unknown;
            v.nations[j].confidence_pct = (i == j) ? 100 : 0;
        }
    }

    refresh_all_intel(sim.current_time());
}

std::int32_t IntelligenceSystem::estimate_army_strength_noisy(
    const military::Army& army,
    std::uint8_t viewer,
    std::int32_t confidence_pct) const noexcept {
    if (mil_ == nullptr) return 0;
    const auto br = mil_->evaluate_army_strength(army.id, false, army.location_province);
    const std::int32_t exact = std::max(1, br.effective_defense);
    if (confidence_pct >= 98) return exact;
    const std::int32_t spread_pct = std::max(5, (100 - confidence_pct) / 2);
    const std::uint32_t h = hash_u32(army.id * 2654435761U + static_cast<std::uint32_t>(viewer) * 97U);
    const std::int32_t signed_off = static_cast<std::int32_t>(h % static_cast<std::uint32_t>(spread_pct * 2 + 1)) - spread_pct;
    return std::max(1, (exact * (100 + signed_off)) / 100);
}

void IntelligenceSystem::upsert_contact(
    NationIntelView& view,
    const military::Army& army,
    std::int32_t strength_est,
    std::int32_t confidence_pct,
    simulation::WorldTime now) noexcept {
    for (ObservedArmyContact& c : view.observed_contacts) {
        if (c.army_id_hint == army.id) {
            c.province_id = army.location_province;
            c.domain = army.domain;
            c.estimated_strength = strength_est;
            c.estimated_units = army.total_quantity();
            c.confidence_pct = confidence_pct;
            c.last_seen_time = now;
            c.moving_toward_us = (army.destination_province != world::kNoProvince &&
                                  world_ != nullptr &&
                                  army.destination_province < world_->provinces.size() &&
                                  world_->provinces[army.destination_province].nation_id == view.nation_id);
            return;
        }
    }
    if (view.observed_contacts.size() >= kMaxObservedContacts) {
        // Reemplazar el contacto más antiguo
        std::size_t oldest = 0;
        for (std::size_t i = 1; i < view.observed_contacts.size(); ++i) {
            if (view.observed_contacts[i].last_seen_time < view.observed_contacts[oldest].last_seen_time) {
                oldest = i;
            }
        }
        view.observed_contacts.erase(view.observed_contacts.begin() + static_cast<std::ptrdiff_t>(oldest));
    }
    ObservedArmyContact c;
    c.army_id_hint = army.id;
    c.owner_nation = army.owner_nation;
    c.province_id = army.location_province;
    c.domain = army.domain;
    c.estimated_strength = strength_est;
    c.estimated_units = army.total_quantity();
    c.confidence_pct = confidence_pct;
    c.last_seen_time = now;
    c.moving_toward_us = (army.destination_province != world::kNoProvince &&
                          world_ != nullptr &&
                          army.destination_province < world_->provinces.size() &&
                          world_->provinces[army.destination_province].nation_id == view.nation_id);
    view.observed_contacts.push_back(c);
}

void IntelligenceSystem::refresh_nation_intel(
    std::uint8_t nation_id,
    simulation::WorldTime now) noexcept {
    if (world_ == nullptr || mil_ == nullptr || diplo_ == nullptr || econ_ == nullptr) return;
    if (nation_id >= views_.size()) return;

    NationIntelView& view = views_[nation_id];
    const std::int64_t elapsed_sec = std::max<std::int64_t>(0, now - view.last_refresh_time);
    const std::int32_t decay = static_cast<std::int32_t>(elapsed_sec / (simulation::kSecondsPerDay / 2));
    view.last_refresh_time = now;

    // 1. Decaimiento natural de contraespionaje y contactos antiguos
    if (decay > 0) {
        view.counter_intel_bonus = std::max(0, view.counter_intel_bonus - decay * 2);
    }

    // 2. Determinar visibilidad provincial (propia, aliada, y frontera adyacente observable)
    const std::size_t p_count = world_->provinces.size();
    std::vector<std::uint8_t> vis_conf(p_count, 0);

    for (std::size_t pid = 0; pid < p_count; ++pid) {
        const world::Province& p = world_->provinces[pid];
        view.provinces[pid].observed_owner = p.nation_id;
        if (p.nation_id == nation_id) {
            vis_conf[pid] = 100U;
        } else if (diplo_->shares_vision(nation_id, p.nation_id)) {
            vis_conf[pid] = 95U;
        }
    }

    for (std::size_t pid = 0; pid < p_count; ++pid) {
        if (vis_conf[pid] < 95U) continue;
        for (const world::ProvinceNeighbor& nb : world_->provinces[pid].neighbors) {
            if (nb.province_id < p_count && vis_conf[nb.province_id] < 78U) {
                vis_conf[nb.province_id] = 78U; // Reconocimiento fronterizo directo
            }
        }
    }

    // Si hay flotas propias cerca de una costa enemiga, revelan parcialmente esa provincia.
    for (const military::Army& a : mil_->armies()) {
        if (!a.is_alive() || a.owner_nation != nation_id) continue;
        if (a.location_province != world::kNoProvince && a.location_province < p_count) {
            if (vis_conf[a.location_province] < 92U) {
                vis_conf[a.location_province] = 92U;
            }
            for (const world::ProvinceNeighbor& nb : world_->provinces[a.location_province].neighbors) {
                if (nb.province_id < p_count && vis_conf[nb.province_id] < 72U) {
                    vis_conf[nb.province_id] = 72U;
                }
            }
        }
    }

    // 3. Actualizar provincias visibles y decaer provincias ocultas
    for (std::size_t pid = 0; pid < p_count; ++pid) {
        ProvinceIntel& pi = view.provinces[pid];
        if (vis_conf[pid] > 0) {
            pi.confidence_pct = static_cast<std::int32_t>(vis_conf[pid]);
            pi.level = (pi.confidence_pct >= 95) ? KnowledgeLevel::Exact : KnowledgeLevel::Observed;
            pi.estimated_strength = 0;
            pi.estimated_units = 0;
            pi.last_updated = now;
        } else if (decay > 0 && pi.confidence_pct > 0) {
            pi.confidence_pct = std::max(0, pi.confidence_pct - decay * 6);
            if (pi.confidence_pct == 0) {
                pi.level = KnowledgeLevel::Unknown;
                pi.estimated_strength = 0;
                pi.estimated_units = 0;
            } else if (pi.confidence_pct < 50) {
                pi.level = KnowledgeLevel::Estimated;
            }
        }
    }

    // 4. Decaer contactos previos
    for (ObservedArmyContact& c : view.observed_contacts) {
        if (decay > 0) {
            c.confidence_pct = std::max(0, c.confidence_pct - decay * 8);
        }
    }
    view.observed_contacts.erase(
        std::remove_if(view.observed_contacts.begin(), view.observed_contacts.end(),
                       [](const ObservedArmyContact& c) { return c.confidence_pct <= 0; }),
        view.observed_contacts.end());

    // 5. Observar ejércitos dentro de provincias visibles (jamás lee ejércitos ocultos en interior enemigo)
    std::array<std::int32_t, kMaxAINations> seen_strength = {};
    std::array<std::int32_t, kMaxAINations> seen_armies = {};
    std::array<std::int32_t, kMaxAINations> seen_navals = {};

    for (const military::Army& a : mil_->armies()) {
        if (!a.is_alive() || a.owner_nation >= views_.size()) continue;
        const std::uint16_t pid = a.location_province;
        const bool is_own_or_ally = (a.owner_nation == nation_id || diplo_->shares_vision(nation_id, a.owner_nation));
        const bool is_prov_visible = (pid != world::kNoProvince && pid < p_count && vis_conf[pid] > 0);
        const bool respect_fow = config_.respect_fog_of_war;

        if (!respect_fow || is_own_or_ally || is_prov_visible) {
            const std::int32_t conf = is_own_or_ally ? 100
                                    : (is_prov_visible ? static_cast<std::int32_t>(vis_conf[pid]) : 85);
            const std::int32_t est = estimate_army_strength_noisy(a, nation_id, conf);
            if (pid != world::kNoProvince && pid < p_count) {
                view.provinces[pid].estimated_strength += est;
                view.provinces[pid].estimated_units += a.total_quantity();
            }
            seen_strength[a.owner_nation] += est;
            seen_armies[a.owner_nation] += 1;
            if (a.domain == military::UnitDomain::Naval) {
                seen_navals[a.owner_nation] += 1;
            }
            if (a.owner_nation != nation_id) {
                upsert_contact(view, a, est, conf, now);
            }
        }
    }

    // 6. Actualizar resumen estimado por nación
    for (std::size_t j = 0; j < views_.size(); ++j) {
        ForeignNationIntel& fi = view.nations[j];
        fi.nation_id = static_cast<std::uint8_t>(j);
        if (j == nation_id) {
            fi.level = KnowledgeLevel::Exact;
            fi.confidence_pct = 100;
            fi.estimated_total_strength = seen_strength[j];
            fi.estimated_army_count = seen_armies[j];
            fi.estimated_naval_count = seen_navals[j];
            fi.counter_intel_level = clamp_i32(25 + view.counter_intel_bonus, 0, 100);
            if (const auto* ne = econ_->nation_economy(static_cast<std::uint8_t>(j))) {
                fi.estimated_money = ne->resources[static_cast<std::size_t>(economy::ResourceId::Money)].stock;
                fi.estimated_food = ne->resources[static_cast<std::size_t>(economy::ResourceId::Food)].stock;
                fi.estimated_economy_health = ne->any_shortage ? -40 : clamp_i32(static_cast<std::int32_t>(ne->balance), -100, 100);
            }
            fi.last_updated = now;
            continue;
        }

        if (diplo_->shares_vision(nation_id, static_cast<std::uint8_t>(j)) || !config_.respect_fog_of_war) {
            fi.level = KnowledgeLevel::Exact;
            fi.confidence_pct = 95;
            fi.estimated_total_strength = seen_strength[j];
            fi.estimated_army_count = seen_armies[j];
            fi.estimated_naval_count = seen_navals[j];
            if (const auto* ne = econ_->nation_economy(static_cast<std::uint8_t>(j))) {
                fi.estimated_money = ne->resources[static_cast<std::size_t>(economy::ResourceId::Money)].stock;
                fi.estimated_food = ne->resources[static_cast<std::size_t>(economy::ResourceId::Food)].stock;
                fi.estimated_economy_health = ne->any_shortage ? -35 : clamp_i32(static_cast<std::int32_t>(ne->balance), -100, 100);
            }
            fi.last_updated = now;
        } else {
            // Solo usa observaciones previas + tropas efectivamente vistas en frontera/espionaje
            if (decay > 0 && fi.confidence_pct > 0) {
                fi.confidence_pct = std::max(0, fi.confidence_pct - decay * 4);
                if (fi.confidence_pct < 35) fi.level = KnowledgeLevel::Estimated;
                if (fi.confidence_pct == 0) fi.level = KnowledgeLevel::Unknown;
            }
            if (seen_strength[j] > 0) {
                // Combina la fuerza observada en frontera sin revelar el total oculto exacto
                fi.estimated_total_strength = std::max(fi.estimated_total_strength, seen_strength[j]);
                fi.estimated_army_count = std::max(fi.estimated_army_count, seen_armies[j]);
                fi.estimated_naval_count = std::max(fi.estimated_naval_count, seen_navals[j]);
                fi.confidence_pct = std::max(fi.confidence_pct, 55);
                if (fi.level == KnowledgeLevel::Unknown) fi.level = KnowledgeLevel::Estimated;
                fi.last_updated = now;
            }
            // Índice de preparación bélica basado exclusivamente en contactos que avanzan hacia nosotros
            std::int32_t prep = 0;
            for (const ObservedArmyContact& c : view.observed_contacts) {
                if (c.owner_nation != j) continue;
                prep += 15;
                if (c.moving_toward_us) prep += 30;
            }
            if (diplo_->is_at_war(nation_id, static_cast<std::uint8_t>(j))) prep += 40;
            fi.war_prep_score = clamp_i32(prep, 0, 100);
        }
    }
}

void IntelligenceSystem::refresh_all_intel(simulation::WorldTime now) noexcept {
    for (std::size_t i = 0; i < views_.size(); ++i) {
        refresh_nation_intel(static_cast<std::uint8_t>(i), now);
    }
}

core::Error IntelligenceSystem::launch_espionage_op(
    std::uint8_t actor_nation,
    std::uint8_t target_nation,
    std::uint16_t target_province,
    EspionageOpType type,
    std::uint32_t* out_op_id) noexcept {
    if (world_ == nullptr || sim_ == nullptr || econ_ == nullptr) {
        return core::Error::make(core::ErrorCode::InvalidState, "Inteligencia no inicializada");
    }
    if (actor_nation >= views_.size()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Nación actora inválida");
    }
    if (type != EspionageOpType::CounterIntel &&
        (target_nation >= views_.size() || target_nation == actor_nation)) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Nación objetivo inválida");
    }
    if (active_ops_count(actor_nation) >= static_cast<std::uint32_t>(config_.max_espionage_ops_active_per_nation)) {
        return core::Error::make(core::ErrorCode::InvalidState, "Límite de operaciones activas alcanzado");
    }

    const EspionageOpConfig& cfg = config_.espionage[static_cast<std::size_t>(type)];
    std::array<std::int64_t, economy::kResourceCount> cost = {};
    cost[static_cast<std::size_t>(economy::ResourceId::Money)] = cfg.money_cost;
    if (!econ_->can_afford(actor_nation, cost)) {
        return core::Error::make(core::ErrorCode::InvalidState, "Fondos insuficientes para operación");
    }
    if (!econ_->spend_resources(actor_nation, cost, sim_->current_time(),
                                simulation::kInvalidEventId, economy::TransactionKind::Expense)) {
        return core::Error::make(core::ErrorCode::InvalidState, "No se pudo descontar coste");
    }

    ActiveEspionageOp op;
    op.op_id = next_op_id_++;
    op.actor_nation = actor_nation;
    op.target_nation = (type == EspionageOpType::CounterIntel) ? actor_nation : target_nation;
    op.target_province = target_province;
    op.type = type;
    op.start_time = sim_->current_time();
    op.completion_time = op.start_time + cfg.duration_seconds;
    op.active = true;
    op.event_id = sim_->schedule_in(
        cfg.duration_seconds,
        kAIEspionageCompleteEvent,
        kAISubsystemId,
        10,
        static_cast<std::uint64_t>(op.op_id),
        static_cast<std::int64_t>(actor_nation),
        "Operación de inteligencia");
    if (op.event_id == simulation::kInvalidEventId) {
        return core::Error::make(core::ErrorCode::InvalidState, "No se pudo programar evento");
    }

    active_ops_.push_back(op);
    ++ops_launched_;
    if (out_op_id) *out_op_id = op.op_id;
    return core::Error::ok();
}

void IntelligenceSystem::handle_espionage_event(
    const simulation::SimulationEvent& ev,
    simulation::WorldTime now) noexcept {
    const std::uint32_t op_id = static_cast<std::uint32_t>(ev.payload_a);
    ActiveEspionageOp found;
    bool ok = false;
    for (ActiveEspionageOp& op : active_ops_) {
        if (op.active && op.op_id == op_id) {
            op.active = false;
            found = op;
            ok = true;
            break;
        }
    }
    active_ops_.erase(
        std::remove_if(active_ops_.begin(), active_ops_.end(),
                       [](const ActiveEspionageOp& o) { return !o.active; }),
        active_ops_.end());
    if (!ok || world_ == nullptr || econ_ == nullptr || mil_ == nullptr || diplo_ == nullptr) return;

    const EspionageOpConfig& cfg = config_.espionage[static_cast<std::size_t>(found.type)];
    const std::int32_t target_ci = (found.target_nation < views_.size())
                                 ? views_[found.target_nation].counter_intel_bonus
                                 : 0;
    const std::int32_t success_chance = clamp_i32(cfg.base_success_pct - target_ci / 2, 10, 95);
    const std::int32_t detect_chance = clamp_i32(cfg.base_detection_pct + target_ci / 2, 5, 95);

    const std::uint32_t roll_s = hash_u32(found.op_id * 1103515245U + static_cast<std::uint32_t>(now)) % 100U;
    const std::uint32_t roll_d = hash_u32(found.op_id * 2246822519U + 13U) % 100U;
    const bool succeeded = (static_cast<std::int32_t>(roll_s) < success_chance);
    const bool detected = (found.type != EspionageOpType::CounterIntel) &&
                          (static_cast<std::int32_t>(roll_d) < detect_chance);

    if (succeeded) ++ops_succeeded_;
    if (detected) ++ops_detected_;

    NationIntelView& actor_view = views_[found.actor_nation];
    if (succeeded) {
        if (found.type == EspionageOpType::CounterIntel) {
            actor_view.counter_intel_bonus = clamp_i32(actor_view.counter_intel_bonus + 20, 0, 60);
        } else if (found.type == EspionageOpType::MilitaryRecon) {
            if (found.target_province < world_->provinces.size()) {
                inject_recon_report(found.actor_nation, found.target_province, 92);
            } else {
                // Revela la provincia enemiga más cercana o todas las fronterizas
                for (const world::Province& p : world_->provinces) {
                    if (p.nation_id == found.target_nation) {
                        inject_recon_report(found.actor_nation, p.id, 84);
                    }
                }
            }
            // Estima fuerza global del objetivo
            std::int32_t tot_str = 0;
            std::int32_t tot_arm = 0;
            for (const military::Army& a : mil_->armies()) {
                if (!a.is_alive() || a.owner_nation != found.target_nation) continue;
                tot_str += estimate_army_strength_noisy(a, found.actor_nation, 88);
                ++tot_arm;
            }
            ForeignNationIntel& fi = actor_view.nations[found.target_nation];
            fi.estimated_total_strength = tot_str;
            fi.estimated_army_count = tot_arm;
            fi.confidence_pct = 86;
            fi.level = KnowledgeLevel::Observed;
            fi.last_updated = now;
        } else if (found.type == EspionageOpType::EconomicIntel) {
            if (const auto* ne = econ_->nation_economy(found.target_nation)) {
                ForeignNationIntel& fi = actor_view.nations[found.target_nation];
                fi.estimated_money = ne->resources[static_cast<std::size_t>(economy::ResourceId::Money)].stock;
                fi.estimated_food = ne->resources[static_cast<std::size_t>(economy::ResourceId::Food)].stock;
                fi.estimated_economy_health = ne->any_shortage ? -45 : clamp_i32(static_cast<std::int32_t>(ne->balance), -100, 100);
                fi.confidence_pct = std::max(fi.confidence_pct, 88);
                fi.level = KnowledgeLevel::Observed;
                fi.last_updated = now;
            }
        } else if (found.type == EspionageOpType::Sabotage) {
            std::uint16_t pid = found.target_province;
            if (pid == world::kNoProvince) {
                for (const world::Province& p : world_->provinces) {
                    if (p.nation_id == found.target_nation) {
                        pid = p.id;
                        break;
                    }
                }
            }
            if (const auto* pe = econ_->province_economy(pid)) {
                const std::int32_t reduced = std::max(55, pe->modifier_pct - 20);
                econ_->set_province_modifier_pct(pid, reduced);
            }
        }
    }

    if (detected) {
        diplo_->adjust_opinion_and_trust(found.actor_nation, found.target_nation, -15, -18);
        diplo_->adjust_global_popularity(found.actor_nation, -5);
    }

    record_event(now, found.actor_nation, found.target_nation, found.type, succeeded, detected,
                 "%s (%s -> %s): %s%s",
                 espionage_op_es(found.type),
                 world_->nations[found.actor_nation].name.c_str(),
                 world_->nations[found.target_nation].name.c_str(),
                 succeeded ? "éxito" : "fallida",
                 detected ? " [DETECTADA]" : "");
}

void IntelligenceSystem::inject_recon_report(
    std::uint8_t viewer_nation,
    std::uint16_t target_province,
    std::int32_t confidence_pct) noexcept {
    if (world_ == nullptr || mil_ == nullptr || viewer_nation >= views_.size()) return;
    if (target_province >= world_->provinces.size()) return;
    const simulation::WorldTime now = (sim_ != nullptr) ? sim_->current_time() : 0;

    NationIntelView& view = views_[viewer_nation];
    ProvinceIntel& pi = view.provinces[target_province];
    pi.observed_owner = world_->provinces[target_province].nation_id;
    pi.confidence_pct = clamp_i32(confidence_pct, 10, 100);
    pi.level = (pi.confidence_pct >= 95) ? KnowledgeLevel::Exact : KnowledgeLevel::Observed;
    pi.estimated_strength = 0;
    pi.estimated_units = 0;
    pi.last_updated = now;

    for (const military::Army& a : mil_->armies()) {
        if (!a.is_alive() || a.location_province != target_province) continue;
        const std::int32_t est = estimate_army_strength_noisy(a, viewer_nation, pi.confidence_pct);
        pi.estimated_strength += est;
        pi.estimated_units += a.total_quantity();
        if (a.owner_nation != viewer_nation) {
            upsert_contact(view, a, est, pi.confidence_pct, now);
        }
    }
}

const NationIntelView* IntelligenceSystem::nation_view(std::uint8_t nation_id) const noexcept {
    if (nation_id >= views_.size()) return nullptr;
    return &views_[nation_id];
}

const ProvinceIntel* IntelligenceSystem::province_intel(
    std::uint8_t viewer,
    std::uint16_t province_id) const noexcept {
    const NationIntelView* v = nation_view(viewer);
    if (v == nullptr || province_id >= v->provinces.size()) return nullptr;
    return &v->provinces[province_id];
}

const ForeignNationIntel* IntelligenceSystem::foreign_intel(
    std::uint8_t viewer,
    std::uint8_t target_nation) const noexcept {
    const NationIntelView* v = nation_view(viewer);
    if (v == nullptr || target_nation >= views_.size()) return nullptr;
    return &v->nations[target_nation];
}

std::uint32_t IntelligenceSystem::active_ops_count(std::uint8_t actor_nation) const noexcept {
    std::uint32_t count = 0U;
    for (const ActiveEspionageOp& op : active_ops_) {
        if (op.active && op.actor_nation == actor_nation) ++count;
    }
    return count;
}

const IntelEventRecord* IntelligenceSystem::recent_event(std::size_t reverse_index) const noexcept {
    if (reverse_index >= log_count_) return nullptr;
    const std::size_t idx =
        (log_head_ + kIntelLogCapacity - 1U - reverse_index) % kIntelLogCapacity;
    return &log_[idx];
}

void IntelligenceSystem::record_event(
    simulation::WorldTime now,
    std::uint8_t actor,
    std::uint8_t target,
    EspionageOpType type,
    bool succeeded,
    bool detected,
    const char* fmt,
    ...) noexcept {
    IntelEventRecord& rec = log_[log_head_];
    rec = IntelEventRecord{};
    rec.world_time = now;
    rec.actor_nation = actor;
    rec.target_nation = target;
    rec.op_type = type;
    rec.succeeded = succeeded;
    rec.detected = detected;

    va_list args;
    va_start(args, fmt);
    std::vsnprintf(rec.summary, sizeof(rec.summary), fmt, args);
    va_end(args);

    log_head_ = (log_head_ + 1U) % kIntelLogCapacity;
    if (log_count_ < kIntelLogCapacity) ++log_count_;
}

std::uint64_t IntelligenceSystem::compute_checksum() const noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    auto mix = [&](std::uint64_t v) {
        h ^= v;
        h *= 1099511628211ULL;
    };
    mix(views_.size());
    mix(ops_launched_);
    mix(ops_succeeded_);
    mix(ops_detected_);
    for (const NationIntelView& v : views_) {
        mix(static_cast<std::uint64_t>(v.counter_intel_bonus));
        mix(v.observed_contacts.size());
    }
    return h;
}

} // namespace engine::ai
