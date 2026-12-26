#include "engine/military/military_system.hpp"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <limits>
#include <queue>
#include <utility>

#include "engine/time/clock.hpp"

namespace engine::military {

namespace {

inline std::uint64_t fnv1a_mix(std::uint64_t hash, std::uint64_t value) noexcept {
    constexpr std::uint64_t kPrime = 1099511628211ULL;
    for (int i = 0; i < 8; ++i) {
        const std::uint8_t byte = static_cast<std::uint8_t>((value >> (i * 8)) & 0xFFULL);
        hash ^= static_cast<std::uint64_t>(byte);
        hash *= kPrime;
    }
    return hash;
}

inline float province_dist_px(const world::WorldMap& world, std::uint16_t a, std::uint16_t b) noexcept {
    if (a >= world.provinces.size() || b >= world.provinces.size()) {
        return 0.0f;
    }
    const float dx = world.provinces[b].center_x - world.provinces[a].center_x;
    const float dy = world.provinces[b].center_y - world.provinces[a].center_y;
    return std::sqrt(dx * dx + dy * dy);
}

inline std::int32_t clamp_i32(std::int32_t v, std::int32_t lo, std::int32_t hi) noexcept {
    return std::max(lo, std::min(hi, v));
}

inline const char* default_army_prefix(UnitDomain domain) noexcept {
    switch (domain) {
        case UnitDomain::Land:  return "Ejército";
        case UnitDomain::Naval: return "Flota";
        case UnitDomain::Air:   return "Escuadra";
        default:                return "Fuerza";
    }
}

bool army_is_submarine_only(const Army& army) noexcept {
    bool found_any = false;
    for (const UnitGroup& g : army.units) {
        if (g.quantity > 0 && g.hp_total > 0) {
            found_any = true;
            if (g.type != UnitType::Submarine) {
                return false;
            }
        }
    }
    return found_any;
}

std::int32_t compute_stack_efficiency(const MilitaryConfig& cfg, std::int32_t qty) noexcept {
    if (qty <= cfg.stack_full_efficiency_units) {
        return 100;
    }
    if (cfg.stack_zero_efficiency_units <= cfg.stack_full_efficiency_units) {
        return 100;
    }
    if (qty >= cfg.stack_zero_efficiency_units) {
        return 35; // Piso operativo mínimo para evitar anulación matemática total
    }
    const std::int32_t span = cfg.stack_zero_efficiency_units - cfg.stack_full_efficiency_units;
    const std::int32_t over = qty - cfg.stack_full_efficiency_units;
    // Degradación lineal de 100% a 35% entre 20 y 50 unidades
    return clamp_i32(100 - (over * 65) / span, 35, 100);
}

std::int32_t army_slowest_speed(const MilitaryConfig& cfg, const Army& army) noexcept {
    std::int32_t slowest = std::numeric_limits<std::int32_t>::max();
    for (const UnitGroup& g : army.units) {
        if (g.quantity <= 0 || g.hp_total <= 0) {
            continue;
        }
        const std::int32_t spd = unit_def(cfg, g.type).speed_px_per_hour;
        if (spd > 0 && spd < slowest) {
            slowest = spd;
        }
    }
    return (slowest == std::numeric_limits<std::int32_t>::max()) ? 0 : slowest;
}

std::int32_t army_max_range_hops(const MilitaryConfig& cfg, const Army& army) noexcept {
    std::int32_t best = 0;
    for (const UnitGroup& g : army.units) {
        if (g.quantity <= 0 || g.hp_total <= 0) {
            continue;
        }
        const std::int32_t r = static_cast<std::int32_t>(unit_def(cfg, g.type).range_hops);
        if (r > best) {
            best = r;
        }
    }
    return best;
}

std::uint16_t pick_coastal_province(
    const world::WorldMap& world,
    std::uint8_t nation_id,
    const NavalGraph* nav = nullptr) noexcept {
    if (nation_id >= world.nations.size()) {
        return world::kNoProvince;
    }
    for (std::uint16_t pid : world.nations[nation_id].provinces) {
        if (pid < world.provinces.size() && world.provinces[pid].is_coastal) {
            if (nav == nullptr || nav->primary_port_for_province(pid) != kInvalidNavalNode) {
                return pid;
            }
        }
    }
    return world::kNoProvince;
}

std::int64_t compute_naval_hop_seconds_impl(
    const MilitaryConfig& cfg,
    const Army& army,
    float dist_px) noexcept {
    const float safe_dist = std::max(4.0f, dist_px);
    std::int32_t speed = army_slowest_speed(cfg, army);
    if (speed <= 0) {
        speed = 10;
    }
    if (army.state == OperationalState::LowSupply) {
        speed = std::max<std::int32_t>(3, (speed * 75) / 100);
    }
    const double hours = static_cast<double>(safe_dist) / static_cast<double>(speed);
    const std::int64_t secs = static_cast<std::int64_t>(std::ceil(hours * static_cast<double>(simulation::kSecondsPerHour)));
    return std::max<std::int64_t>(120, secs);
}

std::uint32_t compute_naval_route_seconds_impl(
    const MilitaryConfig& cfg,
    const NavalGraph& nav,
    const Army& army,
    const std::vector<std::uint32_t>& path) noexcept {
    std::uint64_t total = 0;
    for (std::size_t i = 0; i + 1U < path.size(); ++i) {
        const NavalNode* a = nav.node(path[i]);
        const NavalNode* b = nav.node(path[i + 1U]);
        if (a == nullptr || b == nullptr) continue;
        const float dx = b->x - a->x;
        const float dy = b->y - a->y;
        total += static_cast<std::uint64_t>(compute_naval_hop_seconds_impl(cfg, army, std::sqrt(dx * dx + dy * dy)));
    }
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(total, 0xFFFFFFFFULL));
}

bool valid_docked_port(const NavalGraph& nav, const Army& fleet, std::uint16_t pid) noexcept {
    if (fleet.naval_node_id == kInvalidNavalNode) return false;
    const NavalNode* n = nav.node(fleet.naval_node_id);
    if (n == nullptr) return false;
    return n->kind == NavalNodeKind::Port && n->province_id == pid;
}

std::uint16_t pick_border_province(
    const world::WorldMap& world,
    std::uint8_t nation_id) noexcept {
    if (nation_id >= world.nations.size()) {
        return world::kNoProvince;
    }
    const auto& n = world.nations[nation_id];
    for (std::uint16_t pid : n.provinces) {
        if (pid >= world.provinces.size()) {
            continue;
        }
        for (const world::ProvinceNeighbor& nb : world.provinces[pid].neighbors) {
            if (nb.province_id < world.provinces.size() &&
                world.provinces[nb.province_id].nation_id != nation_id &&
                world.provinces[nb.province_id].nation_id != world::kNoNation) {
                return pid;
            }
        }
    }
    if (n.anchor_province_id < world.provinces.size()) {
        return n.anchor_province_id;
    }
    return n.provinces.empty() ? world::kNoProvince : n.provinces.front();
}

} // namespace

void MilitarySystem::set_status_message(const char* fmt, ...) noexcept {
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(last_message_, sizeof(last_message_), fmt, args);
    va_end(args);
}

void MilitarySystem::reset() noexcept {
    terrain_profile_.clear();
    infra_.clear();
    naval_graph_.clear();
    armies_.clear();
    production_orders_.clear();
    active_battles_.clear();
    amphibious_ops_.clear();
    battle_log_ = {};
    battle_log_head_ = 0;
    battle_log_count_ = 0;
    territory_log_ = {};
    territory_log_head_ = 0;
    territory_log_count_ = 0;
    next_army_id_ = 1U;
    next_unit_id_ = 1U;
    next_order_id_ = 1U;
    next_battle_id_ = 1U;
    next_change_id_ = 1U;
    next_amph_op_id_ = 1U;
    next_upkeep_cycle_ = 1ULL;
    last_upkeep_cycle_ = 0ULL;
    map_dirty_ = false;
    last_message_[0] = '\0';
    diagnostics_ = {};
    world_ = nullptr;
    sim_ = nullptr;
    econ_ = nullptr;
}

core::Error MilitarySystem::initialize(
    world::WorldMap& world,
    simulation::SimulationManager& sim,
    economy::EconomySystem& econ,
    const MilitaryConfig& config,
    const geo::RealScenarioPeriod* real_period,
    const geo::RealMapContext* real_ctx,
    bool spawn_initial_garrisons) noexcept {
    reset();

    if (world.provinces.empty() || world.nations.empty()) {
        return core::Error::make(core::ErrorCode::InvalidArgument,
                                 "El mundo no contiene provincias o naciones válidas");
    }

    config_ = config;
    world_ = &world;
    sim_ = &sim;
    econ_ = &econ;

    build_province_terrain_profile(world, real_period, real_ctx, terrain_profile_);
    infra_.resize(world.provinces.size());
    for (std::size_t i = 0; i < world.provinces.size(); ++i) {
        infra_[i].province_id = static_cast<std::uint16_t>(i);
    }
    const std::vector<std::uint8_t>* extra_land =
        (real_ctx != nullptr && real_ctx->neighbor_land_mask.size() == world.land_mask.size())
            ? &real_ctx->neighbor_land_mask
            : nullptr;
    naval_graph_.build(world, extra_land, 16);

    sim_->scheduler().unregister_subsystem(kMilitarySubsystemId);
    if (!sim_->scheduler().register_subsystem(this)) {
        return core::Error::make(core::ErrorCode::PlatformFailure,
                                 "No se pudo registrar el subsistema militar en SimulationScheduler");
    }

    if (spawn_initial_garrisons) {
        const bool is_real = (real_period != nullptr && real_ctx != nullptr);
        const std::size_t ncount = world.nations.size();
        const std::size_t max_nations_to_seed = is_real ? std::min<std::size_t>(ncount, 8U) : ncount;

        for (std::size_t ni = 0; ni < max_nations_to_seed; ++ni) {
            const std::uint8_t nid = static_cast<std::uint8_t>(ni);
            const std::uint16_t front_pid = pick_border_province(world, nid);
            if (front_pid == world::kNoProvince) {
                continue;
            }

            std::uint32_t main_army = kInvalidMilitaryId;
            char name_buf[64];
            std::snprintf(name_buf, sizeof(name_buf), "Div. %u %s",
                          static_cast<unsigned>(ni + 1U),
                          world.nations[ni].name.substr(0, 12).c_str());

            spawn_units_direct(nid, front_pid, UnitType::Infantry, (ni == 0U) ? 8 : 6, &main_army, name_buf);
            if (main_army != kInvalidMilitaryId) {
                std::uint32_t tmp_id = kInvalidMilitaryId;
                if (ni == 0U) {
                    spawn_units_direct(nid, front_pid, UnitType::Artillery, 2, &tmp_id);
                    if (tmp_id != kInvalidMilitaryId) merge_armies(main_army, tmp_id);
                    tmp_id = kInvalidMilitaryId;
                    spawn_units_direct(nid, front_pid, UnitType::Tank, 1, &tmp_id);
                    if (tmp_id != kInvalidMilitaryId) merge_armies(main_army, tmp_id);
                } else if ((ni % 2U) == 1U) {
                    spawn_units_direct(nid, front_pid, UnitType::Cavalry, 2, &tmp_id);
                    if (tmp_id != kInvalidMilitaryId) merge_armies(main_army, tmp_id);
                } else {
                    spawn_units_direct(nid, front_pid, UnitType::ArmoredCar, 2, &tmp_id);
                    if (tmp_id != kInvalidMilitaryId) merge_armies(main_army, tmp_id);
                }
            }

            const std::uint16_t coast_pid = pick_coastal_province(world, nid, &naval_graph_);
            if (coast_pid != world::kNoProvince && (ni < 4U || !is_real)) {
                std::uint32_t fleet_id = kInvalidMilitaryId;
                std::snprintf(name_buf, sizeof(name_buf), "Flota %u",
                              static_cast<unsigned>(ni + 1U));
                spawn_units_direct(nid, coast_pid, UnitType::Cruiser, 1, &fleet_id, name_buf);
                if (fleet_id != kInvalidMilitaryId) {
                    std::uint32_t trp_id = kInvalidMilitaryId;
                    spawn_units_direct(nid, coast_pid, (ni % 2U == 0U) ? UnitType::Transport : UnitType::Submarine, 1, &trp_id);
                    if (trp_id != kInvalidMilitaryId) merge_armies(fleet_id, trp_id);
                }
            }

            if (ni < 2U) {
                const std::uint16_t air_pid = (world.nations[ni].anchor_province_id < world.provinces.size())
                                                  ? world.nations[ni].anchor_province_id
                                                  : front_pid;
                std::uint32_t air_id = kInvalidMilitaryId;
                std::snprintf(name_buf, sizeof(name_buf), "Esc. Aérea %u",
                              static_cast<unsigned>(ni + 1U));
                spawn_units_direct(nid, air_pid, (ni == 0U) ? UnitType::Fighter : UnitType::Bomber, 2, &air_id, name_buf);
            }
        }
    }

    // Actualizar aislamiento inicial y sincronizar mantenimiento con EconomySystem.
    for (Army& a : armies_) {
        a.isolated = (a.domain == UnitDomain::Naval && a.location_province == world::kNoProvince)
                         ? false
                         : is_province_isolated(a.location_province, a.owner_nation);
    }
    sync_all_nation_upkeep();
    schedule_upkeep_cycle(sim_->current_time());
    diagnostics_.military_checksum = compute_checksum();
    set_status_message("Sistema militar listo (%zu ejércitos desplegados).", armies_.size());
    return core::Error::ok();
}

const ProvinceTerrainInfo* MilitarySystem::province_terrain(std::uint16_t province_id) const noexcept {
    if (province_id >= terrain_profile_.size()) {
        return nullptr;
    }
    return &terrain_profile_[province_id];
}

TerrainModifier MilitarySystem::terrain_modifier_for_province(std::uint16_t province_id) const noexcept {
    const ProvinceTerrainInfo* info = province_terrain(province_id);
    if (info == nullptr) {
        return terrain_mod(config_, TerrainType::Plains);
    }
    return compute_combined_terrain_modifier(config_, *info);
}

void MilitarySystem::on_simulation_event(
    const simulation::SimulationEvent& event,
    const simulation::SimulationTick& tick) {
    if (world_ == nullptr || sim_ == nullptr || econ_ == nullptr) {
        return;
    }
    time::Clock timer;
    const std::uint64_t t0 = timer.now_ns();

    if (event.type == kMilitaryProdCompleteEvent) {
        handle_production_complete(event, tick.world_time);
    } else if (event.type == kMilitaryMoveArriveEvent) {
        handle_move_arrive(event, tick.world_time);
    } else if (event.type == kMilitaryCombatTickEvent) {
        handle_combat_tick(event, tick.world_time);
    } else if (event.type == kMilitaryUpkeepCycleEvent) {
        handle_upkeep_cycle(event, tick.world_time);
    } else if (event.type == kMilitaryEmbarkCompleteEvent) {
        handle_embark_complete(event, tick.world_time);
    } else if (event.type == kMilitaryDisembarkCompleteEvent) {
        handle_disembark_complete(event, tick.world_time);
    } else if (event.type == kMilitaryForcedMarchTickEvent) {
        handle_forced_march_tick(event, tick.world_time);
    } else if (event.type == kMilitaryInfraCompleteEvent) {
        handle_infra_complete(event, tick.world_time);
    }

    diagnostics_.last_event_us = (timer.now_ns() - t0) / 1000ULL;
    diagnostics_.military_checksum = compute_checksum();
}

// ============================================================================
// Economía y producción de unidades
// ============================================================================

std::array<std::int64_t, economy::kResourceCount> MilitarySystem::calculate_unit_cost(
    UnitType type,
    std::int32_t quantity) const noexcept {
    std::array<std::int64_t, economy::kResourceCount> out = {};
    if (quantity <= 0) {
        return out;
    }
    const UnitDefinition& def = unit_def(config_, type);
    for (std::size_t r = 0; r < economy::kResourceCount; ++r) {
        out[r] = def.build_cost[r] * static_cast<std::int64_t>(quantity);
    }
    return out;
}

bool MilitarySystem::can_afford_units(
    std::uint8_t nation_id,
    UnitType type,
    std::int32_t quantity) const noexcept {
    if (econ_ == nullptr || quantity <= 0) {
        return false;
    }
    const auto cost = calculate_unit_cost(type, quantity);
    return econ_->can_afford(nation_id, cost);
}

core::Error MilitarySystem::order_unit_production(
    std::uint8_t nation_id,
    std::uint16_t province_id,
    UnitType type,
    std::int32_t quantity,
    std::uint32_t* out_order_id) noexcept {
    if (world_ == nullptr || sim_ == nullptr || econ_ == nullptr) {
        return core::Error::make(core::ErrorCode::NotInitialized, "Sistema militar no inicializado");
    }
    if (quantity <= 0 || nation_id >= world_->nations.size() || province_id >= world_->provinces.size()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Parámetros de producción inválidos");
    }
    const world::Province& prov = world_->provinces[province_id];
    if (prov.nation_id != nation_id) {
        return core::Error::make(core::ErrorCode::InvalidState, "La provincia no pertenece a la nación");
    }
    const UnitDefinition& def = unit_def(config_, type);
    if (def.requires_coast &&
        (!prov.is_coastal || naval_graph_.primary_port_for_province(province_id) == kInvalidNavalNode)) {
        return core::Error::make(core::ErrorCode::InvalidState,
                                 "Las unidades navales requieren un puerto marítimo navegable");
    }

    const auto cost = calculate_unit_cost(type, quantity);
    if (!econ_->spend_resources(nation_id, cost, sim_->current_time(),
                                simulation::kInvalidEventId,
                                economy::TransactionKind::MilitaryPurchase)) {
        ++diagnostics_.insufficient_funds_rejections;
        set_status_message("Fondos insuficientes para reclutar %d %s.", quantity, def.name_es);
        return core::Error::make(core::ErrorCode::BudgetExceeded, "Recursos insuficientes para reclutar la unidad");
    }

    const std::uint32_t oid = next_order_id_++;
    const std::int64_t delay = std::max<std::int64_t>(60, def.production_time_seconds);
    const simulation::WorldTime now = sim_->current_time();
    const simulation::EventId ev_id = sim_->schedule_in(
        delay,
        kMilitaryProdCompleteEvent,
        kMilitarySubsystemId,
        10,
        static_cast<std::uint64_t>(oid),
        static_cast<std::int64_t>(type),
        "Producción militar");

    if (ev_id == simulation::kInvalidEventId) {
        return core::Error::make(core::ErrorCode::PlatformFailure, "Error al programar evento de producción");
    }

    ProductionOrder order = {};
    order.order_id = oid;
    order.nation_id = nation_id;
    order.province_id = province_id;
    order.unit_type = type;
    order.quantity = quantity;
    order.start_time = now;
    order.completion_time = now + delay;
    order.event_id = ev_id;
    order.paid_cost = cost;
    production_orders_.push_back(order);

    if (out_order_id != nullptr) {
        *out_order_id = oid;
    }
    set_status_message("Orden #%u: %d %s en %s.", oid, quantity, def.name_es, prov.name.c_str());
    return core::Error::ok();
}

core::Error MilitarySystem::spawn_units_direct(
    std::uint8_t nation_id,
    std::uint16_t province_id,
    UnitType type,
    std::int32_t quantity,
    std::uint32_t* out_army_id,
    const char* custom_name) noexcept {
    if (world_ == nullptr) {
        return core::Error::make(core::ErrorCode::NotInitialized, "Sistema militar no inicializado");
    }
    if (quantity <= 0 || nation_id >= world_->nations.size() || province_id >= world_->provinces.size()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Datos inválidos al desplegar unidades");
    }
    const UnitDefinition& def = unit_def(config_, type);
    if (def.requires_coast &&
        (!world_->provinces[province_id].is_coastal ||
         naval_graph_.primary_port_for_province(province_id) == kInvalidNavalNode)) {
        return core::Error::make(core::ErrorCode::InvalidState,
                                 "Unidad naval requiere provincia costera con puerto navegable");
    }

    std::uint32_t army_id = kInvalidMilitaryId;
    const core::Error err = create_empty_army(nation_id, province_id, def.domain, custom_name, army_id);
    if (!err.is_ok()) {
        return err;
    }

    Army* army = find_army_mut(army_id);
    if (army == nullptr) {
        return core::Error::make(core::ErrorCode::UnknownError, "No se pudo localizar el ejército creado");
    }

    UnitGroup g = {};
    g.unit_id = next_unit_id_++;
    g.owner_nation = nation_id;
    g.type = type;
    g.quantity = quantity;
    g.hp_total = quantity * def.max_hp;
    g.state = OperationalState::Active;
    army->units.push_back(g);
    army->isolated = is_province_isolated(province_id, nation_id);

    diagnostics_.total_units_created += static_cast<std::uint64_t>(quantity);
    sync_all_nation_upkeep();

    if (out_army_id != nullptr) {
        *out_army_id = army_id;
    }
    return core::Error::ok();
}

// ============================================================================
// Gestión de ejércitos
// ============================================================================

core::Error MilitarySystem::create_empty_army(
    std::uint8_t nation_id,
    std::uint16_t province_id,
    UnitDomain domain,
    const char* name,
    std::uint32_t& out_army_id) noexcept {
    if (world_ == nullptr) {
        return core::Error::make(core::ErrorCode::NotInitialized, "Sistema militar no inicializado");
    }
    if (nation_id >= world_->nations.size() || province_id >= world_->provinces.size()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Nación o provincia inválida");
    }
    std::uint32_t port_node_id = kInvalidNavalNode;
    float init_x = world_->provinces[province_id].center_x;
    float init_y = world_->provinces[province_id].center_y;
    if (domain == UnitDomain::Naval) {
        if (!world_->provinces[province_id].is_coastal) {
            return core::Error::make(core::ErrorCode::InvalidState, "Una flota solo puede situarse en costa");
        }
        port_node_id = naval_graph_.primary_port_for_province(province_id);
        const NavalNode* pn = naval_graph_.node(port_node_id);
        if (pn == nullptr) {
            return core::Error::make(core::ErrorCode::InvalidState,
                                     "La provincia no dispone de puerto marítimo navegable");
        }
        init_x = pn->x;
        init_y = pn->y;
    }

    Army a = {};
    a.id = next_army_id_++;
    if (name != nullptr && name[0] != '\0') {
        a.name = name;
    } else {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "%s #%u", default_army_prefix(domain), a.id);
        a.name = buf;
    }
    a.owner_nation = nation_id;
    a.domain = domain;
    a.location_province = province_id;
    a.origin_province = province_id;
    a.destination_province = world::kNoProvince;
    a.naval_node_id = port_node_id;
    a.nav_x = init_x;
    a.nav_y = init_y;
    a.hop_start_x = init_x;
    a.hop_start_y = init_y;
    a.hop_end_x = init_x;
    a.hop_end_y = init_y;
    a.morale = config_.initial_morale;
    a.organization = config_.initial_organization;
    a.supply_pct = 100;
    a.isolated = is_province_isolated(province_id, nation_id);
    a.state = OperationalState::Active;
    armies_.push_back(std::move(a));

    ++diagnostics_.armies_created;
    out_army_id = armies_.back().id;
    return core::Error::ok();
}

core::Error MilitarySystem::split_army(
    std::uint32_t source_army_id,
    UnitType type_to_split,
    std::int32_t quantity_to_split,
    std::uint32_t& out_new_army_id) noexcept {
    if (quantity_to_split <= 0) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Cantidad a dividir inválida");
    }
    Army* src = find_army_mut(source_army_id);
    if (src == nullptr || !src->is_alive()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Ejército origen no válido");
    }
    if (src->state == OperationalState::InCombat || src->active_battle_id != kInvalidMilitaryId) {
        return core::Error::make(core::ErrorCode::InvalidState, "No se puede dividir un ejército en combate");
    }
    if (src->amphibious_state == AmphibiousState::PreparingEmbark ||
        src->amphibious_state == AmphibiousState::Landing ||
        src->amphibious_state == AmphibiousState::PreparingLanding) {
        return core::Error::make(core::ErrorCode::InvalidState, "Cancele la operación anfibia antes de dividir");
    }

    std::size_t g_idx = src->units.size();
    for (std::size_t i = 0; i < src->units.size(); ++i) {
        if (src->units[i].type == type_to_split && src->units[i].quantity > 0) {
            g_idx = i;
            break;
        }
    }
    if (g_idx >= src->units.size()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Tipo de unidad no presente en el ejército");
    }
    if (quantity_to_split > src->units[g_idx].quantity) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Cantidad superior a la disponible");
    }
    if (src->total_quantity() <= quantity_to_split) {
        return core::Error::make(core::ErrorCode::InvalidState, "El ejército origen debe conservar al menos una unidad");
    }
    if (src->domain == UnitDomain::Naval && src->is_carrying_troops()) {
        const std::int32_t lost_cap = quantity_to_split * unit_def(config_, type_to_split).transport_capacity;
        const std::int32_t remaining_cap = src->transport_capacity_total(config_) - lost_cap;
        if (remaining_cap < src->cargo_used(config_)) {
            return core::Error::make(core::ErrorCode::InvalidState,
                                     "No se puede reducir la flota por debajo de la carga embarcada");
        }
    }

    const std::uint8_t owner = src->owner_nation;
    const std::uint16_t loc = src->location_province;
    const UnitDomain dom = src->domain;
    const std::uint32_t src_naval_node = src->naval_node_id;
    const float src_nav_x = src->nav_x;
    const float src_nav_y = src->nav_y;
    const std::int32_t src_morale = src->morale;
    const std::int32_t src_org = src->organization;
    const std::int32_t src_exp = src->experience;
    const std::int32_t src_supply = src->supply_pct;
    const std::int32_t group_exp = src->units[g_idx].experience;

    const std::int32_t orig_qty = src->units[g_idx].quantity;
    const std::int32_t orig_hp = src->units[g_idx].hp_total;
    const std::int32_t moved_hp = (quantity_to_split == orig_qty)
                                      ? orig_hp
                                      : std::max<std::int32_t>(1, (orig_hp * quantity_to_split) / orig_qty);
    const std::int32_t remaining_hp = std::max<std::int32_t>(0, orig_hp - moved_hp);

    src->units[g_idx].quantity -= quantity_to_split;
    src->units[g_idx].hp_total = remaining_hp;
    cleanup_destroyed_units(*src);

    std::uint32_t new_id = kInvalidMilitaryId;
    if (dom == UnitDomain::Naval && loc == world::kNoProvince) {
        // División en alta mar conservando nodo marítimo exacto sobre el agua.
        Army a = {};
        a.id = next_army_id_++;
        char buf[48];
        std::snprintf(buf, sizeof(buf), "%s #%u", default_army_prefix(dom), a.id);
        a.name = buf;
        a.owner_nation = owner;
        a.domain = dom;
        a.location_province = world::kNoProvince;
        a.origin_province = world::kNoProvince;
        a.destination_province = world::kNoProvince;
        a.naval_node_id = src_naval_node;
        a.nav_x = src_nav_x;
        a.nav_y = src_nav_y;
        a.hop_start_x = src_nav_x;
        a.hop_start_y = src_nav_y;
        a.hop_end_x = src_nav_x;
        a.hop_end_y = src_nav_y;
        a.state = OperationalState::Active;
        armies_.push_back(std::move(a));
        ++diagnostics_.armies_created;
        new_id = armies_.back().id;
    } else {
        const core::Error err = create_empty_army(owner, loc, dom, nullptr, new_id);
        if (!err.is_ok()) {
            return err;
        }
    }

    Army* dst = find_army_mut(new_id);
    if (dst == nullptr) {
        return core::Error::make(core::ErrorCode::UnknownError, "Error interno creando ejército dividido");
    }
    if (dom == UnitDomain::Naval) {
        dst->naval_node_id = src_naval_node;
        dst->nav_x = src_nav_x;
        dst->nav_y = src_nav_y;
        dst->hop_start_x = src_nav_x;
        dst->hop_start_y = src_nav_y;
        dst->hop_end_x = src_nav_x;
        dst->hop_end_y = src_nav_y;
    }
    dst->morale = src_morale;
    dst->organization = src_org;
    dst->experience = src_exp;
    dst->supply_pct = src_supply;
    UnitGroup g = {};
    g.unit_id = next_unit_id_++;
    g.owner_nation = owner;
    g.type = type_to_split;
    g.quantity = quantity_to_split;
    g.hp_total = moved_hp;
    g.experience = group_exp;
    g.state = OperationalState::Active;
    dst->units.push_back(g);

    ++diagnostics_.armies_split;
    out_new_army_id = new_id;
    set_status_message("Ejército #%u dividido en #%u (%d %s).",
                       source_army_id, new_id, quantity_to_split, unit_def(config_, type_to_split).name_es);
    return core::Error::ok();
}

core::Error MilitarySystem::merge_armies(
    std::uint32_t target_army_id,
    std::uint32_t source_army_id) noexcept {
    if (target_army_id == source_army_id) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "No se puede fusionar un ejército consigo mismo");
    }
    Army* dst = find_army_mut(target_army_id);
    Army* src = find_army_mut(source_army_id);
    if (dst == nullptr || src == nullptr || !dst->is_alive() || !src->is_alive()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Ejército no válido para fusión");
    }
    if (dst->owner_nation != src->owner_nation) {
        return core::Error::make(core::ErrorCode::InvalidState, "Solo se pueden fusionar ejércitos aliados");
    }
    if (dst->domain != src->domain) {
        return core::Error::make(core::ErrorCode::InvalidState, "Solo se pueden fusionar ejércitos del mismo dominio");
    }
    if (dst->domain == UnitDomain::Naval) {
        if (dst->naval_node_id != src->naval_node_id || dst->naval_node_id == kInvalidNavalNode) {
            return core::Error::make(core::ErrorCode::InvalidState, "Las flotas deben estar en el mismo punto marítimo");
        }
    } else if (dst->location_province != src->location_province) {
        return core::Error::make(core::ErrorCode::InvalidState, "Los ejércitos deben estar en la misma provincia");
    }
    if (dst->active_battle_id != kInvalidMilitaryId || src->active_battle_id != kInvalidMilitaryId) {
        return core::Error::make(core::ErrorCode::InvalidState, "No se pueden fusionar ejércitos en combate");
    }
    if (dst->amphibious_state == AmphibiousState::PreparingEmbark ||
        src->amphibious_state == AmphibiousState::PreparingEmbark ||
        dst->amphibious_state == AmphibiousState::Landing ||
        src->amphibious_state == AmphibiousState::Landing ||
        dst->amphibious_state == AmphibiousState::PreparingLanding ||
        src->amphibious_state == AmphibiousState::PreparingLanding) {
        return core::Error::make(core::ErrorCode::InvalidState,
                                 "No se pueden fusionar ejércitos con operación anfibia en curso");
    }

    if (dst->domain == UnitDomain::Naval) {
        const std::int32_t combined_cap =
            dst->transport_capacity_total(config_) + src->transport_capacity_total(config_);
        const std::int32_t combined_cargo =
            dst->cargo_used(config_) + src->cargo_used(config_);
        if (combined_cargo > combined_cap) {
            return core::Error::make(core::ErrorCode::InvalidState,
                                     "La capacidad combinada de la flota no cubre la carga");
        }
    }

    cancel_move_order(source_army_id);

    const std::int32_t dst_qty = dst->total_quantity();
    const std::int32_t src_qty = src->total_quantity();
    const std::int32_t total_qty = std::max<std::int32_t>(1, dst_qty + src_qty);
    dst->morale = (dst->morale * dst_qty + src->morale * src_qty) / total_qty;
    dst->organization = (dst->organization * dst_qty + src->organization * src_qty) / total_qty;
    dst->experience = (dst->experience * dst_qty + src->experience * src_qty) / total_qty;
    dst->supply_pct = (dst->supply_pct * dst_qty + src->supply_pct * src_qty) / total_qty;
    dst->total_losses += src->total_losses;

    for (const UnitGroup& sg : src->units) {
        if (sg.quantity <= 0 || sg.hp_total <= 0) {
            continue;
        }
        bool merged = false;
        for (UnitGroup& dg : dst->units) {
            if (dg.type == sg.type) {
                const std::int32_t qsum = std::max<std::int32_t>(1, dg.quantity + sg.quantity);
                dg.experience = (dg.experience * dg.quantity + sg.experience * sg.quantity) / qsum;
                dg.quantity += sg.quantity;
                dg.hp_total += sg.hp_total;
                merged = true;
                break;
            }
        }
        if (!merged) {
            dst->units.push_back(sg);
        }
    }

    // Transferir tropas embarcadas sin pérdida ni duplicación al fusionar flotas.
    if (dst->domain == UnitDomain::Naval && !src->embarked_forces.empty()) {
        for (EmbarkedForce& sef : src->embarked_forces) {
            if (sef.total_quantity() <= 0) continue;
            bool found_ef = false;
            for (EmbarkedForce& def : dst->embarked_forces) {
                if (def.army_id == sef.army_id) {
                    const std::int32_t dq = def.total_quantity();
                    const std::int32_t sq = sef.total_quantity();
                    const std::int32_t tq = std::max<std::int32_t>(1, dq + sq);
                    def.morale = (def.morale * dq + sef.morale * sq) / tq;
                    def.organization = (def.organization * dq + sef.organization * sq) / tq;
                    def.experience = (def.experience * dq + sef.experience * sq) / tq;
                    def.supply_pct = (def.supply_pct * dq + sef.supply_pct * sq) / tq;
                    for (const UnitGroup& sg : sef.units) {
                        bool mg = false;
                        for (UnitGroup& dg : def.units) {
                            if (dg.type == sg.type) {
                                const std::int32_t gsum = std::max<std::int32_t>(1, dg.quantity + sg.quantity);
                                dg.experience = (dg.experience * dg.quantity + sg.experience * sg.quantity) / gsum;
                                dg.quantity += sg.quantity;
                                dg.hp_total += sg.hp_total;
                                mg = true;
                                break;
                            }
                        }
                        if (!mg) def.units.push_back(sg);
                    }
                    found_ef = true;
                    break;
                }
            }
            if (!found_ef) {
                dst->embarked_forces.push_back(std::move(sef));
            }
        }
        src->embarked_forces.clear();
    }

    src->units.clear();
    src->state = OperationalState::Destroyed;
    ++diagnostics_.armies_merged;
    sync_all_nation_upkeep();
    set_status_message("Ejército #%u fusionado en #%u.", source_army_id, target_army_id);
    return core::Error::ok();
}

bool MilitarySystem::destroy_army(std::uint32_t army_id) noexcept {
    Army* a = find_army_mut(army_id);
    if (a == nullptr || a->state == OperationalState::Destroyed) {
        return false;
    }
    if (a->move_event_id != simulation::kInvalidEventId && sim_ != nullptr) {
        sim_->cancel_event(a->move_event_id);
        a->move_event_id = simulation::kInvalidEventId;
    }
    stop_forced_march_internal(*a);
    cancel_ops_for_fleet(army_id);
    cancel_amphibious_operation(army_id);
    if (a->domain == UnitDomain::Naval && a->is_carrying_troops()) {
        apply_sinking_casualties(*a, config_.sinking_cargo_loss_pct, a->location_province);
    }
    const std::int32_t remaining = a->total_quantity();
    diagnostics_.total_units_destroyed += static_cast<std::uint64_t>(std::max<std::int32_t>(0, remaining));
    a->total_losses += remaining;
    a->units.clear();
    a->embarked_forces.clear();
    a->state = OperationalState::Destroyed;
    a->amphibious_state = AmphibiousState::None;
    a->active_battle_id = kInvalidMilitaryId;
    sync_all_nation_upkeep();
    return true;
}

ArmyStrengthBreakdown MilitarySystem::evaluate_army_strength(
    std::uint32_t army_id,
    bool is_attacking,
    std::uint16_t battle_province) const noexcept {
    ArmyStrengthBreakdown out = {};
    const Army* army = find_army(army_id);
    if (army == nullptr || !army->is_alive()) {
        return out;
    }

    const std::uint16_t pid = (battle_province != world::kNoProvince) ? battle_province : army->location_province;
    const TerrainModifier tm = terrain_modifier_for_province(pid);

    std::int32_t raw_atk = 0;
    std::int32_t raw_def = 0;
    std::int32_t hp_sum = 0;
    std::int32_t max_hp_sum = 0;
    bool has_inf_or_screen = false;
    bool has_armor_or_art = false;
    bool has_artillery = false;

    for (const UnitGroup& g : army->units) {
        if (g.quantity <= 0 || g.hp_total <= 0) {
            continue;
        }
        const UnitDefinition& def = unit_def(config_, g.type);
        const std::int32_t group_max = std::max<std::int32_t>(1, g.quantity * def.max_hp);
        raw_atk += def.attack * g.quantity;
        raw_def += def.defense * g.quantity;
        hp_sum += g.hp_total;
        max_hp_sum += group_max;

        if (g.type == UnitType::Infantry || g.type == UnitType::Tank || g.type == UnitType::ArmoredCar) {
            has_inf_or_screen = true;
        }
        if (g.type == UnitType::Tank || g.type == UnitType::ArmoredCar || g.type == UnitType::Artillery) {
            has_armor_or_art = true;
        }
        if (g.type == UnitType::Artillery) {
            has_artillery = true;
        }
    }

    const std::int32_t hp_pct = (max_hp_sum > 0) ? clamp_i32((hp_sum * 100) / max_hp_sum, 20, 100) : 0;
    const std::int32_t stack_pct = compute_stack_efficiency(config_, army->total_quantity());
    const std::int32_t morale_pct = clamp_i32(45 + (army->morale * 35 + army->organization * 25) / 100, 40, 110);
    const std::int32_t supply_factor = clamp_i32(55 + (army->supply_pct * 45) / 100, 50, 100);

    std::int32_t combined_pct = 0;
    if (army->domain == UnitDomain::Land) {
        if (has_inf_or_screen && has_armor_or_art) {
            combined_pct = config_.combined_arms_bonus_pct;
        } else if (has_artillery && !has_inf_or_screen) {
            combined_pct = -config_.unscreened_artillery_penalty_pct;
        }
    }

    std::int32_t terrain_atk_pct = 100;
    std::int32_t terrain_def_pct = 100;
    if (army->domain == UnitDomain::Land) {
        terrain_atk_pct = tm.attacker_power_pct;
        terrain_def_pct = tm.defender_power_pct;
    }

    const auto apply_chain = [&](std::int32_t base_val, std::int32_t terrain_pct) -> std::int32_t {
        std::int64_t v = base_val;
        v = (v * hp_pct) / 100;
        v = (v * stack_pct) / 100;
        v = (v * morale_pct) / 100;
        v = (v * supply_factor) / 100;
        v = (v * (100 + combined_pct)) / 100;
        v = (v * terrain_pct) / 100;
        if (army->isolated) {
            v = (v * 82) / 100;
        }
        return static_cast<std::int32_t>(std::max<std::int64_t>(1, v));
    };

    out.raw_attack = raw_atk;
    out.raw_defense = raw_def;
    out.effective_attack = apply_chain(raw_atk, terrain_atk_pct);
    out.effective_defense = apply_chain(raw_def, terrain_def_pct);
    out.stack_efficiency_pct = stack_pct;
    out.morale_factor_pct = morale_pct;
    out.combined_arms_pct = combined_pct;
    out.terrain_attack_pct = is_attacking ? terrain_atk_pct : 100;
    out.terrain_defense_pct = is_attacking ? 100 : terrain_def_pct;
    out.max_range_hops = army_max_range_hops(config_, *army);
    out.slowest_speed_px_h = army_slowest_speed(config_, *army);
    return out;
}

std::array<std::int64_t, economy::kResourceCount> MilitarySystem::nation_upkeep(
    std::uint8_t nation_id) const noexcept {
    std::array<std::int64_t, economy::kResourceCount> total = {};
    for (const Army& a : armies_) {
        if (!a.is_alive()) {
            continue;
        }
        if (a.owner_nation == nation_id) {
            for (const UnitGroup& g : a.units) {
                if (g.quantity <= 0) {
                    continue;
                }
                const UnitDefinition& def = unit_def(config_, g.type);
                for (std::size_t r = 0; r < economy::kResourceCount; ++r) {
                    total[r] += def.upkeep_per_cycle[r] * static_cast<std::int64_t>(g.quantity);
                }
            }
        }
        // Mantener el coste económico de las tropas embarcadas en flotas.
        for (const EmbarkedForce& ef : a.embarked_forces) {
            if (ef.owner_nation != nation_id) {
                continue;
            }
            for (const UnitGroup& g : ef.units) {
                if (g.quantity <= 0) {
                    continue;
                }
                const UnitDefinition& def = unit_def(config_, g.type);
                for (std::size_t r = 0; r < economy::kResourceCount; ++r) {
                    total[r] += def.upkeep_per_cycle[r] * static_cast<std::int64_t>(g.quantity);
                }
            }
        }
    }
    if (world_ != nullptr) {
        for (const ProvinceInfrastructure& pi : infra_) {
            if (!pi.has_railroad || pi.province_id >= world_->provinces.size()) {
                continue;
            }
            if (world_->provinces[pi.province_id].nation_id == nation_id) {
                for (std::size_t r = 0; r < economy::kResourceCount; ++r) {
                    total[r] += config_.railroad_upkeep_per_day[r];
                }
            }
        }
    }
    return total;
}

void MilitarySystem::sync_all_nation_upkeep() noexcept {
    if (world_ == nullptr || econ_ == nullptr) {
        return;
    }
    for (std::size_t ni = 0; ni < world_->nations.size(); ++ni) {
        const std::uint8_t nid = static_cast<std::uint8_t>(ni);
        econ_->set_military_upkeep(nid, nation_upkeep(nid));
    }
}

// ============================================================================
// Movimiento y rutas por grafo
// ============================================================================

bool MilitarySystem::can_step_between(
    UnitDomain domain,
    std::uint16_t from_pid,
    std::uint16_t to_pid,
    float& out_dist_px) const noexcept {
    if (world_ == nullptr || from_pid >= world_->provinces.size() || to_pid >= world_->provinces.size() ||
        from_pid == to_pid) {
        return false;
    }
    // Separación estricta: las unidades navales nunca usan el grafo terrestre ni saltan por provincia.
    if (domain == UnitDomain::Naval) {
        out_dist_px = 0.0f;
        return false;
    }

    const world::Province& a = world_->provinces[from_pid];
    const float dist = province_dist_px(*world_, from_pid, to_pid);
    out_dist_px = std::max(8.0f, dist);

    if (domain == UnitDomain::Air) {
        return dist <= static_cast<float>(config_.max_air_hop_distance_px);
    }

    // Dominio terrestre: únicamente entre provincias vecinas en el grafo.
    for (const world::ProvinceNeighbor& nb : a.neighbors) {
        if (nb.province_id == to_pid) {
            return true;
        }
    }
    return false;
}

const ProvinceInfrastructure* MilitarySystem::province_infrastructure(
    std::uint16_t province_id) const noexcept {
    if (province_id >= infra_.size()) {
        return nullptr;
    }
    return &infra_[province_id];
}

bool MilitarySystem::nation_has_coal_for_rail(std::uint8_t nation_id) const noexcept {
    if (econ_ == nullptr) {
        return false;
    }
    const economy::NationalEconomy* ne = econ_->nation_economy(nation_id);
    if (ne == nullptr) {
        return false;
    }
    return ne->resources[static_cast<std::size_t>(economy::ResourceId::Coal)].stock > 0;
}

bool MilitarySystem::is_railroad_operational_for(
    std::uint16_t province_id,
    std::uint8_t army_nation) const noexcept {
    if (world_ == nullptr || province_id >= infra_.size() || province_id >= world_->provinces.size()) {
        return false;
    }
    if (!infra_[province_id].has_railroad) {
        return false;
    }
    const std::uint8_t owner = world_->provinces[province_id].nation_id;
    if (!can_nation_transit(army_nation, owner) || are_nations_hostile(army_nation, owner)) {
        return false;
    }
    return nation_has_coal_for_rail(owner);
}

std::int32_t MilitarySystem::territory_speed_modifier_pct(
    std::uint8_t army_nation,
    std::uint16_t province_id) const noexcept {
    if (world_ == nullptr || province_id >= world_->provinces.size()) {
        return 100;
    }
    const std::uint8_t owner = world_->provinces[province_id].nation_id;
    if (owner == army_nation) {
        return config_.own_territory_speed_pct;
    }
    if (owner < world_->nations.size() &&
        can_nation_transit(army_nation, owner) &&
        !are_nations_hostile(army_nation, owner)) {
        return config_.allied_territory_speed_pct;
    }
    return config_.enemy_territory_speed_pct;
}

std::int32_t MilitarySystem::army_hp_speed_modifier_pct(const Army& army) const noexcept {
    const std::int32_t max_hp = army.max_hp_total(config_);
    if (max_hp <= 0) {
        return 100;
    }
    const std::int32_t hp_pct = clamp_i32((army.total_hp() * 100) / max_hp, 0, 100);
    const std::int32_t thr = std::max<std::int32_t>(1, config_.low_hp_slowdown_threshold_pct);
    if (hp_pct >= thr) {
        return 100;
    }
    const std::int32_t min_pct = clamp_i32(config_.low_hp_min_speed_pct, 10, 100);
    const std::int32_t scaled = min_pct + ((100 - min_pct) * hp_pct) / thr;
    return clamp_i32(scaled, min_pct, 100);
}

bool MilitarySystem::land_hop_crossing_point(
    std::uint16_t from_pid,
    std::uint16_t to_pid,
    float& out_bx,
    float& out_by) const noexcept {
    out_bx = 0.0f;
    out_by = 0.0f;
    if (world_ == nullptr || from_pid >= world_->provinces.size() || to_pid >= world_->provinces.size()) {
        return false;
    }
    for (const world::ProvinceNeighbor& nb : world_->provinces[from_pid].neighbors) {
        if (nb.province_id == to_pid && nb.has_border_point) {
            out_bx = nb.border_x;
            out_by = nb.border_y;
            return true;
        }
    }
    return false;
}

float MilitarySystem::land_hop_distance_px(
    std::uint16_t from_pid,
    std::uint16_t to_pid) const noexcept {
    if (world_ == nullptr || from_pid >= world_->provinces.size() || to_pid >= world_->provinces.size()) {
        return 0.0f;
    }
    float bx = 0.0f, by = 0.0f;
    if (land_hop_crossing_point(from_pid, to_pid, bx, by)) {
        const auto& a = world_->provinces[from_pid];
        const auto& b = world_->provinces[to_pid];
        const float d1 = std::sqrt((bx - a.center_x) * (bx - a.center_x) + (by - a.center_y) * (by - a.center_y));
        const float d2 = std::sqrt((b.center_x - bx) * (b.center_x - bx) + (b.center_y - by) * (b.center_y - by));
        return std::max(8.0f, d1 + d2);
    }
    return std::max(8.0f, province_dist_px(*world_, from_pid, to_pid));
}

void MilitarySystem::compute_land_hop_segments(
    const Army& army,
    std::uint16_t from_pid,
    std::uint16_t to_pid,
    float& out_d1,
    float& out_d2,
    std::int64_t& out_sec1,
    std::int64_t& out_sec2) const noexcept {
    out_d1 = 4.0f;
    out_d2 = 4.0f;
    out_sec1 = 300;
    out_sec2 = 300;
    if (world_ == nullptr || from_pid >= world_->provinces.size() || to_pid >= world_->provinces.size()) {
        return;
    }
    float bx = 0.0f, by = 0.0f;
    if (land_hop_crossing_point(from_pid, to_pid, bx, by)) {
        const auto& a = world_->provinces[from_pid];
        const auto& b = world_->provinces[to_pid];
        out_d1 = std::max(2.0f, std::sqrt((bx - a.center_x) * (bx - a.center_x) + (by - a.center_y) * (by - a.center_y)));
        out_d2 = std::max(2.0f, std::sqrt((b.center_x - bx) * (b.center_x - bx) + (b.center_y - by) * (b.center_y - by)));
    } else {
        const float total_d = std::max(8.0f, province_dist_px(*world_, from_pid, to_pid));
        out_d1 = total_d * 0.5f;
        out_d2 = total_d * 0.5f;
    }

    std::int32_t base = army_slowest_speed(config_, army);
    if (base <= 0) {
        base = 6;
    }
    const std::int32_t hp_pct = army_hp_speed_modifier_pct(army);
    const std::int32_t supply_pct = (army.state == OperationalState::LowSupply) ? 75 : 100;
    const std::int32_t fm_pct =
        (army.forced_march && army.state != OperationalState::LowSupply &&
         army.state != OperationalState::Retreating)
            ? (100 + config_.forced_march_speed_bonus_pct)
            : 100;

    auto segment_speed = [&](std::uint16_t pid) -> double {
        const TerrainModifier tm = terrain_modifier_for_province(pid);
        const std::int32_t terr_pct = territory_speed_modifier_pct(army.owner_nation, pid);
        double spd = static_cast<double>(base);
        spd *= static_cast<double>(tm.land_speed_pct) / 100.0;
        spd *= static_cast<double>(terr_pct) / 100.0;
        spd *= static_cast<double>(hp_pct) / 100.0;
        spd *= static_cast<double>(supply_pct) / 100.0;
        spd *= static_cast<double>(fm_pct) / 100.0;
        if (is_railroad_operational_for(pid, army.owner_nation)) {
            spd *= static_cast<double>(config_.railroad_speed_pct) / 100.0;
        }
        return std::max(1.0, spd);
    };

    const double h1 = static_cast<double>(out_d1) / segment_speed(from_pid);
    const double h2 = static_cast<double>(out_d2) / segment_speed(to_pid);
    out_sec1 = std::max<std::int64_t>(240, static_cast<std::int64_t>(std::ceil(h1 * static_cast<double>(simulation::kSecondsPerHour))));
    out_sec2 = std::max<std::int64_t>(240, static_cast<std::int64_t>(std::ceil(h2 * static_cast<double>(simulation::kSecondsPerHour))));
}

std::int32_t MilitarySystem::effective_army_speed_px_h(
    std::uint32_t army_id,
    std::uint16_t in_province) const noexcept {
    const Army* army = find_army(army_id);
    if (army == nullptr || !army->is_alive()) {
        return 0;
    }
    std::int32_t base = army_slowest_speed(config_, *army);
    if (base <= 0) {
        return 0;
    }
    double spd = static_cast<double>(base);
    spd *= static_cast<double>(army_hp_speed_modifier_pct(*army)) / 100.0;
    if (army->state == OperationalState::LowSupply) {
        spd *= 0.75;
    }
    if (army->domain == UnitDomain::Land) {
        const std::uint16_t pid = (in_province != world::kNoProvince) ? in_province : army->location_province;
        if (world_ != nullptr && pid < world_->provinces.size()) {
            const TerrainModifier tm = terrain_modifier_for_province(pid);
            spd *= static_cast<double>(tm.land_speed_pct) / 100.0;
            spd *= static_cast<double>(territory_speed_modifier_pct(army->owner_nation, pid)) / 100.0;
            if (is_railroad_operational_for(pid, army->owner_nation)) {
                spd *= static_cast<double>(config_.railroad_speed_pct) / 100.0;
            }
        }
        if (army->forced_march && army->state != OperationalState::LowSupply) {
            spd *= static_cast<double>(100 + config_.forced_march_speed_bonus_pct) / 100.0;
        }
    }
    return std::max<std::int32_t>(1, static_cast<std::int32_t>(std::lround(spd)));
}

std::int64_t MilitarySystem::compute_hop_seconds(
    const Army& army,
    std::uint16_t from_pid,
    std::uint16_t to_pid,
    float& out_dist_px) const noexcept {
    if (army.domain == UnitDomain::Land) {
        float d1 = 0.0f, d2 = 0.0f;
        std::int64_t sec1 = 0, sec2 = 0;
        compute_land_hop_segments(army, from_pid, to_pid, d1, d2, sec1, sec2);
        out_dist_px = std::max(8.0f, d1 + d2);
        return std::max<std::int64_t>(600, sec1 + sec2);
    }
    out_dist_px = std::max(8.0f, province_dist_px(*world_, from_pid, to_pid));
    std::int32_t speed = army_slowest_speed(config_, army);
    if (speed <= 0) {
        speed = 6;
    }
    double eff = static_cast<double>(speed);
    eff *= static_cast<double>(army_hp_speed_modifier_pct(army)) / 100.0;
    if (army.state == OperationalState::LowSupply) {
        eff *= 0.75;
    }
    eff = std::max(2.0, eff);
    const double hours = static_cast<double>(out_dist_px) / eff;
    const std::int64_t secs = static_cast<std::int64_t>(std::ceil(hours * static_cast<double>(simulation::kSecondsPerHour)));
    return std::max<std::int64_t>(600, secs);
}

void MilitarySystem::army_world_position(
    const Army& army,
    simulation::WorldTime now,
    float& out_x,
    float& out_y) const noexcept {
    if (army.domain == UnitDomain::Naval) {
        if (!army.naval_route.empty() && army.move_event_id != simulation::kInvalidEventId &&
            army.move_eta_time > army.move_start_time) {
            const double span = static_cast<double>(army.move_eta_time - army.move_start_time);
            const double elapsed = static_cast<double>(now - army.move_start_time);
            const float t = static_cast<float>(std::max(0.0, std::min(1.0, elapsed / span)));
            out_x = army.hop_start_x + (army.hop_end_x - army.hop_start_x) * t;
            out_y = army.hop_start_y + (army.hop_end_y - army.hop_start_y) * t;
            return;
        }
        if (army.naval_node_id != kInvalidNavalNode) {
            out_x = army.nav_x;
            out_y = army.nav_y;
            return;
        }
    }
    if (world_ != nullptr && army.location_province < world_->provinces.size()) {
        const auto& p = world_->provinces[army.location_province];
        if (!army.route.empty() && army.route_index < army.route.size() &&
            army.move_event_id != simulation::kInvalidEventId &&
            army.move_eta_time > army.move_start_time &&
            army.route[army.route_index] < world_->provinces.size()) {
            const std::uint16_t next_pid = army.route[army.route_index];
            const auto& np = world_->provinces[next_pid];
            const double span = static_cast<double>(army.move_eta_time - army.move_start_time);
            const double elapsed = static_cast<double>(now - army.move_start_time);
            const double frac = std::max(0.0, std::min(1.0, elapsed / span));
            float bx = 0.0f, by = 0.0f;
            if (army.domain == UnitDomain::Land &&
                land_hop_crossing_point(army.location_province, next_pid, bx, by)) {
                float d1 = 0.0f, d2 = 0.0f;
                std::int64_t sec1 = 0, sec2 = 0;
                compute_land_hop_segments(army, army.location_province, next_pid, d1, d2, sec1, sec2);
                const double tot_s = static_cast<double>(std::max<std::int64_t>(1, sec1 + sec2));
                const double s1_frac = static_cast<double>(sec1) / tot_s;
                if (frac <= s1_frac && s1_frac > 1e-6) {
                    const float u = static_cast<float>(frac / s1_frac);
                    out_x = p.center_x + (bx - p.center_x) * u;
                    out_y = p.center_y + (by - p.center_y) * u;
                } else {
                    const double rem = std::max(1e-6, 1.0 - s1_frac);
                    const float u = static_cast<float>(std::max(0.0, std::min(1.0, (frac - s1_frac) / rem)));
                    out_x = bx + (np.center_x - bx) * u;
                    out_y = by + (np.center_y - by) * u;
                }
                return;
            }
            const float t = static_cast<float>(frac);
            out_x = p.center_x + (np.center_x - p.center_x) * t;
            out_y = p.center_y + (np.center_y - p.center_y) * t;
            return;
        }
        out_x = p.center_x;
        out_y = p.center_y;
        return;
    }
    out_x = army.nav_x;
    out_y = army.nav_y;
}

core::Error MilitarySystem::find_naval_route_to_province(
    std::uint32_t army_id,
    std::uint16_t destination_province,
    std::vector<std::uint32_t>& out_nodes,
    float& out_distance_px,
    std::int64_t& out_travel_seconds) const noexcept {
    out_nodes.clear();
    out_distance_px = 0.0f;
    out_travel_seconds = 0;

    if (world_ == nullptr) {
        return core::Error::make(core::ErrorCode::NotInitialized, "Sistema militar no inicializado");
    }
    const Army* army = find_army(army_id);
    if (army == nullptr || !army->is_alive() || army->domain != UnitDomain::Naval) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Flota naval no válida");
    }
    if (destination_province >= world_->provinces.size()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Provincia destino inexistente");
    }
    if (!world_->provinces[destination_province].is_coastal) {
        return core::Error::make(core::ErrorCode::InvalidState,
                                 "Destino interior: use agua o puerto");
    }
    if (army->naval_node_id == kInvalidNavalNode) {
        return core::Error::make(core::ErrorCode::InvalidState, "La flota no está vinculada a un nodo marítimo");
    }
    if (destination_province == army->location_province &&
        valid_docked_port(naval_graph_, *army, destination_province)) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "La flota ya está atracada en ese puerto");
    }
    if (!naval_graph_.find_path_to_province(army->naval_node_id, destination_province, out_nodes, out_distance_px)) {
        return core::Error::make(core::ErrorCode::InvalidState,
                                 "Sin ruta marítima (cuenca aislada)");
    }
    if (!naval_graph_.validate_path(out_nodes)) {
        out_nodes.clear();
        return core::Error::make(core::ErrorCode::InvalidState, "Ruta marítima rechazada por colisión con tierra");
    }
    out_travel_seconds = static_cast<std::int64_t>(
        compute_naval_route_seconds_impl(config_, naval_graph_, *army, out_nodes));
    return core::Error::ok();
}

core::Error MilitarySystem::find_naval_route_to_point(
    std::uint32_t army_id,
    float world_x,
    float world_y,
    std::vector<std::uint32_t>& out_nodes,
    float& out_distance_px,
    std::int64_t& out_travel_seconds) const noexcept {
    out_nodes.clear();
    out_distance_px = 0.0f;
    out_travel_seconds = 0;

    if (world_ == nullptr) {
        return core::Error::make(core::ErrorCode::NotInitialized, "Sistema militar no inicializado");
    }
    const Army* army = find_army(army_id);
    if (army == nullptr || !army->is_alive() || army->domain != UnitDomain::Naval) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Flota naval no válida");
    }
    if (army->naval_node_id == kInvalidNavalNode) {
        return core::Error::make(core::ErrorCode::InvalidState, "La flota no está vinculada a un nodo marítimo");
    }
    const int ix = static_cast<int>(std::floor(world_x));
    const int iy = static_cast<int>(std::floor(world_y));
    if (!naval_graph_.is_water(ix, iy)) {
        return core::Error::make(core::ErrorCode::InvalidState,
                                 "Destino en tierra: elija agua o puerto");
    }
    const std::uint32_t goal_node = naval_graph_.nearest_node_to_water(world_x, world_y, 64.0f);
    if (goal_node == kInvalidNavalNode) {
        return core::Error::make(core::ErrorCode::InvalidState, "No hay zona marítima navegable cercana");
    }
    if (goal_node == army->naval_node_id) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "La flota ya está en esa zona marítima");
    }
    if (!naval_graph_.find_path_nodes(army->naval_node_id, goal_node, out_nodes, out_distance_px)) {
        return core::Error::make(core::ErrorCode::InvalidState,
                                 "Sin ruta marítima entre la flota y esa cuenca");
    }
    if (!naval_graph_.validate_path(out_nodes)) {
        out_nodes.clear();
        return core::Error::make(core::ErrorCode::InvalidState, "Ruta marítima rechazada por colisión con tierra");
    }
    out_travel_seconds = static_cast<std::int64_t>(
        compute_naval_route_seconds_impl(config_, naval_graph_, *army, out_nodes));
    return core::Error::ok();
}

core::Error MilitarySystem::find_route(
    std::uint32_t army_id,
    std::uint16_t destination_province,
    std::vector<std::uint16_t>& out_route,
    float& out_distance_px,
    std::int64_t& out_travel_seconds) const noexcept {
    out_route.clear();
    out_distance_px = 0.0f;
    out_travel_seconds = 0;

    if (world_ == nullptr) {
        return core::Error::make(core::ErrorCode::NotInitialized, "Sistema militar no inicializado");
    }
    const Army* army = find_army(army_id);
    if (army == nullptr || !army->is_alive()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Ejército no válido");
    }
    if (destination_province >= world_->provinces.size()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Provincia destino inexistente");
    }
    // Las flotas consultan exclusivamente el grafo marítimo (nunca devuelven provincias terrestres intermedias).
    if (army->domain == UnitDomain::Naval) {
        std::vector<std::uint32_t> nodes;
        const core::Error err = find_naval_route_to_province(
            army_id, destination_province, nodes, out_distance_px, out_travel_seconds);
        if (!err.is_ok()) {
            return err;
        }
        out_route.push_back(destination_province);
        return core::Error::ok();
    }
    if (destination_province == army->location_province) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "El ejército ya está en esa provincia");
    }

    const std::size_t n = world_->provinces.size();
    const std::uint16_t start = army->location_province;
    if (start >= n) {
        return core::Error::make(core::ErrorCode::InvalidState, "Provincia origen inválida");
    }
    std::vector<std::int64_t> best_sec(n, std::numeric_limits<std::int64_t>::max());
    std::vector<float> best_dist(n, 0.0f);
    std::vector<std::uint16_t> parent(n, world::kNoProvince);

    using QNode = std::pair<std::int64_t, std::uint16_t>;
    std::priority_queue<QNode, std::vector<QNode>, std::greater<QNode>> pq;
    best_sec[start] = 0;
    pq.push({0, start});

    while (!pq.empty()) {
        const auto [cur_sec, u] = pq.top();
        pq.pop();
        if (cur_sec != best_sec[u]) {
            continue;
        }
        if (u == destination_province) {
            break;
        }

        if (army->domain == UnitDomain::Land) {
            for (const world::ProvinceNeighbor& nb : world_->provinces[u].neighbors) {
                const std::uint16_t v = nb.province_id;
                float d = 0.0f;
                if (!can_step_between(army->domain, u, v, d)) {
                    continue;
                }
                // No atravesar provincias neutrales intermedias sin derecho de paso o alianza.
                if (v != destination_province &&
                    !can_nation_transit(army->owner_nation, world_->provinces[v].nation_id)) {
                    continue;
                }
                const std::int64_t hop = compute_hop_seconds(*army, u, v, d);
                if (cur_sec + hop < best_sec[v]) {
                    best_sec[v] = cur_sec + hop;
                    best_dist[v] = best_dist[u] + d;
                    parent[v] = u;
                    pq.push({best_sec[v], v});
                }
            }
        } else {
            // Dominio aéreo: evalúa saltos dentro del alcance configurado.
            for (std::size_t vi = 0; vi < n; ++vi) {
                const std::uint16_t v = static_cast<std::uint16_t>(vi);
                if (v == u) continue;
                float d = 0.0f;
                if (!can_step_between(army->domain, u, v, d)) {
                    continue;
                }
                const std::int64_t hop = compute_hop_seconds(*army, u, v, d);
                if (cur_sec + hop < best_sec[v]) {
                    best_sec[v] = cur_sec + hop;
                    best_dist[v] = best_dist[u] + d;
                    parent[v] = u;
                    pq.push({best_sec[v], v});
                }
            }
        }
    }

    if (best_sec[destination_province] == std::numeric_limits<std::int64_t>::max()) {
        return core::Error::make(core::ErrorCode::InvalidState, "No existe ruta válida para este dominio");
    }

    std::uint16_t cur = destination_province;
    while (cur != start && cur != world::kNoProvince) {
        out_route.push_back(cur);
        cur = parent[cur];
    }
    std::reverse(out_route.begin(), out_route.end());
    out_distance_px = best_dist[destination_province];
    out_travel_seconds = best_sec[destination_province];
    return core::Error::ok();
}

void MilitarySystem::schedule_next_move_hop(Army& army, simulation::WorldTime now) {
    if (sim_ == nullptr) {
        return;
    }
    if (army.domain == UnitDomain::Naval) {
        if (army.naval_route_index + 1U >= army.naval_route.size()) {
            return;
        }
        const NavalNode* cur_n = naval_graph_.node(army.naval_route[army.naval_route_index]);
        const NavalNode* next_n = naval_graph_.node(army.naval_route[army.naval_route_index + 1U]);
        if (cur_n == nullptr || next_n == nullptr) {
            return;
        }
        const float dx = next_n->x - cur_n->x;
        const float dy = next_n->y - cur_n->y;
        const float dist = std::sqrt(dx * dx + dy * dy);
        const std::int64_t hop_sec = compute_naval_hop_seconds_impl(config_, army, dist);
        ++army.move_token;
        army.hop_start_x = cur_n->x;
        army.hop_start_y = cur_n->y;
        army.hop_end_x = next_n->x;
        army.hop_end_y = next_n->y;
        army.nav_x = cur_n->x;
        army.nav_y = cur_n->y;
        army.move_start_time = now;
        army.move_eta_time = now + hop_sec;
        army.state = (army.state == OperationalState::Retreating)
                         ? OperationalState::Retreating
                         : OperationalState::InTransit;
        army.move_event_id = sim_->schedule_in(
            hop_sec,
            kMilitaryMoveArriveEvent,
            kMilitarySubsystemId,
            20,
            static_cast<std::uint64_t>(army.id),
            army.move_token,
            "Tramo naval completado");
        return;
    }

    if (army.route_index >= army.route.size()) {
        return;
    }
    const std::uint16_t next_pid = army.route[army.route_index];
    float dist = 0.0f;
    const std::int64_t hop_sec = compute_hop_seconds(army, army.location_province, next_pid, dist);
    ++army.move_token;
    army.move_start_time = now;
    army.move_eta_time = now + hop_sec;
    army.state = (army.state == OperationalState::Retreating) ? OperationalState::Retreating : OperationalState::InTransit;
    army.move_event_id = sim_->schedule_in(
        hop_sec,
        kMilitaryMoveArriveEvent,
        kMilitarySubsystemId,
        20,
        static_cast<std::uint64_t>(army.id),
        army.move_token,
        "Llegada de ejército");
}

core::Error MilitarySystem::issue_naval_move_to_node(
    std::uint32_t army_id,
    std::uint32_t goal_node_id) noexcept {
    Army* army = find_army_mut(army_id);
    if (army == nullptr || !army->is_alive() || army->domain != UnitDomain::Naval) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Flota naval no válida");
    }
    if (army->active_battle_id != kInvalidMilitaryId) {
        return core::Error::make(core::ErrorCode::InvalidState, "Use Retirada para salir de un combate activo");
    }
    if (army->amphibious_state == AmphibiousState::Landing ||
        army->amphibious_state == AmphibiousState::PreparingLanding) {
        return core::Error::make(core::ErrorCode::InvalidState,
                                 "Cancele el desembarco antes de mover la flota");
    }
    if (army->naval_node_id == kInvalidNavalNode || naval_graph_.node(goal_node_id) == nullptr) {
        return core::Error::make(core::ErrorCode::InvalidState, "Nodo marítimo inválido");
    }
    if (army->naval_node_id == goal_node_id) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "La flota ya está en esa posición marítima");
    }

    std::vector<std::uint32_t> nodes;
    float total_dist = 0.0f;
    if (!naval_graph_.find_path_nodes(army->naval_node_id, goal_node_id, nodes, total_dist) ||
        !naval_graph_.validate_path(nodes) || nodes.size() < 2U) {
        ++diagnostics_.invalid_routes_rejected;
        set_status_message("Ruta marítima rechazada: sin paso navegable por agua.");
        return core::Error::make(core::ErrorCode::InvalidState,
                                 "Sin ruta marítima disponible entre estos puntos");
    }

    if (army->move_event_id != simulation::kInvalidEventId && sim_ != nullptr) {
        sim_->cancel_event(army->move_event_id);
        army->move_event_id = simulation::kInvalidEventId;
    }

    const NavalNode* goal_n = naval_graph_.node(goal_node_id);
    const std::int64_t total_sec = static_cast<std::int64_t>(
        compute_naval_route_seconds_impl(config_, naval_graph_, *army, nodes));
    army->origin_province = army->location_province;
    army->destination_province = goal_n->province_id;
    army->route.clear();
    army->route_index = 0;
    army->naval_route = std::move(nodes);
    army->naval_route_index = 0;
    army->state = OperationalState::InTransit;
    schedule_next_move_hop(*army, sim_->current_time());
    ++diagnostics_.moves_ordered;

    if (goal_n->province_id != world::kNoProvince && goal_n->province_id < world_->provinces.size()) {
        set_status_message("%s navega hacia puerto de %s (~%.1f h).",
                           army->name.c_str(),
                           world_->provinces[goal_n->province_id].name.c_str(),
                           static_cast<double>(total_sec) / 3600.0);
    } else {
        set_status_message("%s navega hacia zona marítima #%u (~%.1f h).",
                           army->name.c_str(),
                           static_cast<unsigned>(goal_n->sea_zone_id),
                           static_cast<double>(total_sec) / 3600.0);
    }
    return core::Error::ok();
}

core::Error MilitarySystem::issue_naval_move_to_point(
    std::uint32_t army_id,
    float world_x,
    float world_y) noexcept {
    std::vector<std::uint32_t> nodes;
    float dist = 0.0f;
    std::int64_t secs = 0;
    const core::Error err = find_naval_route_to_point(army_id, world_x, world_y, nodes, dist, secs);
    if (!err.is_ok()) {
        ++diagnostics_.invalid_routes_rejected;
        set_status_message("Ruta marítima rechazada: %s.", err.message);
        return err;
    }
    return issue_naval_move_to_node(army_id, nodes.back());
}

core::Error MilitarySystem::issue_move_order(
    std::uint32_t army_id,
    std::uint16_t destination_province) noexcept {
    Army* army = find_army_mut(army_id);
    if (army == nullptr || !army->is_alive()) {
        if (is_army_embarked(army_id)) {
            return core::Error::make(core::ErrorCode::InvalidState,
                                     "Las tropas embarcadas no pueden moverse por tierra");
        }
        return core::Error::make(core::ErrorCode::InvalidArgument, "Ejército no válido");
    }
    if (army->active_battle_id != kInvalidMilitaryId) {
        return core::Error::make(core::ErrorCode::InvalidState, "Use Retirada para salir de un combate activo");
    }
    if (army->amphibious_state == AmphibiousState::PreparingEmbark) {
        return core::Error::make(core::ErrorCode::InvalidState,
                                 "Cancele el embarque antes de mover el ejército");
    }
    if (army->amphibious_state == AmphibiousState::Landing ||
        army->amphibious_state == AmphibiousState::PreparingLanding) {
        return core::Error::make(core::ErrorCode::InvalidState,
                                 "Cancele el desembarco antes de mover la flota");
    }

    // Ruta estrictamente marítima para buques y transportes.
    if (army->domain == UnitDomain::Naval) {
        std::vector<std::uint32_t> nodes;
        float total_dist = 0.0f;
        std::int64_t total_sec = 0;
        const core::Error rerr = find_naval_route_to_province(
            army_id, destination_province, nodes, total_dist, total_sec);
        if (!rerr.is_ok()) {
            ++diagnostics_.invalid_routes_rejected;
            set_status_message("Ruta rechazada: %s.", rerr.message);
            return rerr;
        }
        return issue_naval_move_to_node(army_id, nodes.back());
    }

    std::vector<std::uint16_t> route;
    float total_dist = 0.0f;
    std::int64_t total_sec = 0;
    const core::Error rerr = find_route(army_id, destination_province, route, total_dist, total_sec);
    if (!rerr.is_ok()) {
        ++diagnostics_.invalid_routes_rejected;
        set_status_message("Ruta rechazada: %s.", rerr.message);
        return rerr;
    }

    if (army->move_event_id != simulation::kInvalidEventId && sim_ != nullptr) {
        sim_->cancel_event(army->move_event_id);
        army->move_event_id = simulation::kInvalidEventId;
    }

    army->origin_province = army->location_province;
    army->destination_province = destination_province;
    army->route = std::move(route);
    army->route_index = 0;
    army->naval_route.clear();
    army->naval_route_index = 0;
    army->state = OperationalState::InTransit;
    schedule_next_move_hop(*army, sim_->current_time());
    ++diagnostics_.moves_ordered;
    set_status_message("%s hacia %s (ETA ~%.1f h).",
                       army->name.c_str(),
                       world_->provinces[destination_province].name.c_str(),
                       static_cast<double>(total_sec) / 3600.0);
    return core::Error::ok();
}

core::Error MilitarySystem::change_move_destination(
    std::uint32_t army_id,
    std::uint16_t new_destination_province) noexcept {
    return issue_move_order(army_id, new_destination_province);
}

bool MilitarySystem::cancel_move_order(std::uint32_t army_id) noexcept {
    Army* army = find_army_mut(army_id);
    if (army == nullptr || (army->route.empty() && army->naval_route.empty())) {
        return false;
    }
    if (army->move_event_id != simulation::kInvalidEventId && sim_ != nullptr) {
        sim_->cancel_event(army->move_event_id);
        army->move_event_id = simulation::kInvalidEventId;
    }
    if (army->domain == UnitDomain::Naval) {
        const NavalNode* n = naval_graph_.node(army->naval_node_id);
        if (n != nullptr) {
            army->nav_x = n->x;
            army->nav_y = n->y;
            army->hop_start_x = n->x;
            army->hop_start_y = n->y;
            army->hop_end_x = n->x;
            army->hop_end_y = n->y;
        }
        army->naval_route.clear();
        army->naval_route_index = 0;
    }
    ++army->move_token;
    stop_forced_march_internal(*army);
    army->route.clear();
    army->route_index = 0;
    army->destination_province = world::kNoProvince;
    if (army->state == OperationalState::InTransit) {
        army->state = OperationalState::Active;
    }
    ++diagnostics_.moves_cancelled;
    set_status_message("Movimiento cancelado para %s.", army->name.c_str());
    return true;
}

void MilitarySystem::stop_forced_march_internal(Army& army) noexcept {
    if (army.forced_march_event_id != simulation::kInvalidEventId && sim_ != nullptr) {
        sim_->cancel_event(army.forced_march_event_id);
        army.forced_march_event_id = simulation::kInvalidEventId;
    }
    ++army.forced_march_token;
    army.forced_march = false;
}

void MilitarySystem::rescale_active_land_hop(Army& army, simulation::WorldTime now) {
    if (sim_ == nullptr || army.domain != UnitDomain::Land ||
        army.route.empty() || army.route_index >= army.route.size() ||
        army.move_event_id == simulation::kInvalidEventId) {
        return;
    }
    const double span = static_cast<double>(std::max<std::int64_t>(1, army.move_eta_time - army.move_start_time));
    const double frac = std::max(0.0, std::min(0.99, static_cast<double>(now - army.move_start_time) / span));
    const double rem_frac = std::max(0.01, 1.0 - frac);

    float dist = 0.0f;
    const std::uint16_t next_pid = army.route[army.route_index];
    const std::int64_t full_hop = compute_hop_seconds(army, army.location_province, next_pid, dist);
    const std::int64_t new_rem = std::max<std::int64_t>(60, static_cast<std::int64_t>(std::llround(rem_frac * static_cast<double>(full_hop))));
    const std::int64_t new_elapsed = std::max<std::int64_t>(0, full_hop - new_rem);

    sim_->cancel_event(army.move_event_id);
    ++army.move_token;
    army.move_start_time = now - new_elapsed;
    army.move_eta_time = now + new_rem;
    army.move_event_id = sim_->schedule_in(
        new_rem,
        kMilitaryMoveArriveEvent,
        kMilitarySubsystemId,
        20,
        static_cast<std::uint64_t>(army.id),
        army.move_token,
        "Llegada de ejército");
}

core::Error MilitarySystem::set_forced_march(std::uint32_t army_id, bool enabled) noexcept {
    if (world_ == nullptr || sim_ == nullptr) {
        return core::Error::make(core::ErrorCode::NotInitialized, "Sistema militar no inicializado");
    }
    Army* army = find_army_mut(army_id);
    if (army == nullptr || !army->is_alive()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Ejército no válido");
    }
    if (army->domain != UnitDomain::Land) {
        return core::Error::make(core::ErrorCode::InvalidState, "La marcha forzada solo aplica a fuerzas terrestres");
    }
    if (enabled == army->forced_march) {
        return core::Error::ok();
    }
    if (!enabled) {
        stop_forced_march_internal(*army);
        rescale_active_land_hop(*army, sim_->current_time());
        set_status_message("Marcha forzada desactivada para %s.", army->name.c_str());
        return core::Error::ok();
    }
    if (army->active_battle_id != kInvalidMilitaryId || army->state == OperationalState::Retreating) {
        return core::Error::make(core::ErrorCode::InvalidState, "No se puede forzar marcha en combate o retirada");
    }
    if (army->state == OperationalState::LowSupply) {
        return core::Error::make(core::ErrorCode::InvalidState, "Suministro insuficiente para marcha forzada");
    }
    const std::int32_t mhp = std::max<std::int32_t>(1, army->max_hp_total(config_));
    const std::int32_t hp_pct = (army->total_hp() * 100) / mhp;
    if (hp_pct <= config_.forced_march_min_hp_pct || army->organization <= 25) {
        return core::Error::make(core::ErrorCode::InvalidState, "Salud o cohesión demasiado baja para marcha forzada");
    }

    army->forced_march = true;
    ++army->forced_march_token;
    if (army->forced_march_event_id != simulation::kInvalidEventId) {
        sim_->cancel_event(army->forced_march_event_id);
    }
    army->forced_march_event_id = sim_->schedule_in(
        config_.forced_march_tick_seconds,
        kMilitaryForcedMarchTickEvent,
        kMilitarySubsystemId,
        24,
        static_cast<std::uint64_t>(army->id),
        army->forced_march_token,
        "Desgaste marcha forzada");
    ++diagnostics_.forced_marches_activated;
    rescale_active_land_hop(*army, sim_->current_time());
    set_status_message("%s en marcha forzada (+%d%% vel., desgaste horario).",
                       army->name.c_str(),
                       config_.forced_march_speed_bonus_pct);
    return core::Error::ok();
}

void MilitarySystem::handle_forced_march_tick(
    const simulation::SimulationEvent& ev,
    simulation::WorldTime now) {
    const std::uint32_t aid = static_cast<std::uint32_t>(ev.payload_a);
    const std::int64_t tok = ev.payload_b;
    Army* army = find_army_mut(aid);
    if (army == nullptr || !army->is_alive() || !army->forced_march || army->forced_march_token != tok) {
        return;
    }
    army->forced_march_event_id = simulation::kInvalidEventId;

    if (army->domain != UnitDomain::Land ||
        army->active_battle_id != kInvalidMilitaryId ||
        army->state == OperationalState::LowSupply ||
        army->state == OperationalState::Retreating) {
        stop_forced_march_internal(*army);
        return;
    }

    if (army->state == OperationalState::InTransit && !army->route.empty()) {
        const std::int32_t mhp = std::max<std::int32_t>(1, army->max_hp_total(config_));
        const std::int32_t cur_hp = army->total_hp();
        const std::int32_t min_hp = std::max<std::int32_t>(1, (mhp * config_.forced_march_min_hp_pct) / 100);
        if (cur_hp > min_hp) {
            std::int32_t dmg = std::max<std::int32_t>(1, (mhp * config_.forced_march_hp_attrition_pct) / 100);
            dmg = std::min(dmg, cur_hp - min_hp);
            if (dmg > 0) {
                std::array<std::int32_t, kUnitTypeCount> losses = {};
                apply_damage_to_army(*army, dmg, losses);
            }
        }
        if (!army->is_alive()) {
            stop_forced_march_internal(*army);
            return;
        }
        army->organization = clamp_i32(army->organization - config_.forced_march_org_loss_per_hour, 10, 100);
        army->morale = clamp_i32(army->morale - 1, 15, 100);
        ++diagnostics_.forced_march_ticks;

        const std::int32_t new_hp_pct = (army->total_hp() * 100) / std::max<std::int32_t>(1, army->max_hp_total(config_));
        if (new_hp_pct <= config_.forced_march_min_hp_pct || army->organization <= 25) {
            stop_forced_march_internal(*army);
            rescale_active_land_hop(*army, now);
            set_status_message("%s detiene marcha forzada por agotamiento.", army->name.c_str());
            return;
        }
        rescale_active_land_hop(*army, now);
    }

    army->forced_march_event_id = sim_->schedule_in(
        config_.forced_march_tick_seconds,
        kMilitaryForcedMarchTickEvent,
        kMilitarySubsystemId,
        24,
        static_cast<std::uint64_t>(army->id),
        army->forced_march_token,
        "Desgaste marcha forzada");
}

core::Error MilitarySystem::order_railroad_construction(
    std::uint8_t nation_id,
    std::uint16_t province_id) noexcept {
    if (world_ == nullptr || sim_ == nullptr || econ_ == nullptr) {
        return core::Error::make(core::ErrorCode::NotInitialized, "Sistema militar no inicializado");
    }
    if (nation_id >= world_->nations.size() || province_id >= world_->provinces.size() ||
        province_id >= infra_.size()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Provincia o nación inválida");
    }
    const world::Province& prov = world_->provinces[province_id];
    if (prov.nation_id != nation_id) {
        return core::Error::make(core::ErrorCode::InvalidState, "La provincia no pertenece a la nación");
    }
    ProvinceInfrastructure& pi = infra_[province_id];
    if (pi.has_railroad || pi.railroad_building) {
        return core::Error::make(core::ErrorCode::InvalidState, "El ferrocarril ya existe o está en obra");
    }
    if (!econ_->spend_resources(nation_id, config_.railroad_build_cost, sim_->current_time(),
                                simulation::kInvalidEventId, economy::TransactionKind::MilitaryPurchase)) {
        ++diagnostics_.insufficient_funds_rejections;
        set_status_message("Recursos insuficientes para construir ferrocarril en %s.", prov.name.c_str());
        return core::Error::make(core::ErrorCode::BudgetExceeded, "Recursos insuficientes para ferrocarril");
    }

    ++pi.railroad_token;
    pi.railroad_building = true;
    const std::int64_t dur = std::max<std::int64_t>(60, config_.railroad_build_time_seconds);
    pi.railroad_complete_time = sim_->current_time() + dur;
    pi.railroad_event_id = sim_->schedule_in(
        dur,
        kMilitaryInfraCompleteEvent,
        kMilitarySubsystemId,
        12,
        static_cast<std::uint64_t>(province_id) | (static_cast<std::uint64_t>(InfrastructureType::Railroad) << 16U),
        pi.railroad_token,
        "Ferrocarril completado");
    set_status_message("Construyendo ferrocarril en %s (%.0f h).",
                       prov.name.c_str(), static_cast<double>(dur) / 3600.0);
    return core::Error::ok();
}

core::Error MilitarySystem::order_harbor_construction(
    std::uint8_t nation_id,
    std::uint16_t province_id) noexcept {
    if (world_ == nullptr || sim_ == nullptr || econ_ == nullptr) {
        return core::Error::make(core::ErrorCode::NotInitialized, "Sistema militar no inicializado");
    }
    if (nation_id >= world_->nations.size() || province_id >= world_->provinces.size() ||
        province_id >= infra_.size()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Provincia o nación inválida");
    }
    const world::Province& prov = world_->provinces[province_id];
    if (prov.nation_id != nation_id) {
        return core::Error::make(core::ErrorCode::InvalidState, "La provincia no pertenece a la nación");
    }
    if (!prov.is_coastal) {
        return core::Error::make(core::ErrorCode::InvalidState, "Solo las provincias costeras admiten puertos");
    }
    ProvinceInfrastructure& pi = infra_[province_id];
    if (pi.has_harbor || pi.harbor_building) {
        return core::Error::make(core::ErrorCode::InvalidState, "El puerto ya existe o está en obra");
    }
    if (!econ_->spend_resources(nation_id, config_.harbor_build_cost, sim_->current_time(),
                                simulation::kInvalidEventId, economy::TransactionKind::MilitaryPurchase)) {
        ++diagnostics_.insufficient_funds_rejections;
        set_status_message("Recursos insuficientes para construir puerto en %s.", prov.name.c_str());
        return core::Error::make(core::ErrorCode::BudgetExceeded, "Recursos insuficientes para puerto");
    }

    ++pi.harbor_token;
    pi.harbor_building = true;
    const std::int64_t dur = std::max<std::int64_t>(60, config_.harbor_build_time_seconds);
    pi.harbor_complete_time = sim_->current_time() + dur;
    pi.harbor_event_id = sim_->schedule_in(
        dur,
        kMilitaryInfraCompleteEvent,
        kMilitarySubsystemId,
        12,
        static_cast<std::uint64_t>(province_id) | (static_cast<std::uint64_t>(InfrastructureType::Harbor) << 16U),
        pi.harbor_token,
        "Puerto completado");
    set_status_message("Construyendo puerto en %s (%.0f h).",
                       prov.name.c_str(), static_cast<double>(dur) / 3600.0);
    return core::Error::ok();
}

void MilitarySystem::handle_infra_complete(
    const simulation::SimulationEvent& ev,
    simulation::WorldTime /*now*/) {
    const std::uint16_t pid = static_cast<std::uint16_t>(ev.payload_a & 0xFFFFU);
    const auto kind = static_cast<InfrastructureType>((ev.payload_a >> 16U) & 0xFFU);
    if (world_ == nullptr || pid >= infra_.size() || pid >= world_->provinces.size()) {
        return;
    }
    ProvinceInfrastructure& pi = infra_[pid];
    if (kind == InfrastructureType::Railroad) {
        if (!pi.railroad_building || pi.railroad_token != ev.payload_b) {
            return;
        }
        pi.railroad_building = false;
        pi.railroad_event_id = simulation::kInvalidEventId;
        pi.has_railroad = true;
        ++diagnostics_.railroads_built;
        sync_all_nation_upkeep();
        set_status_message("Ferrocarril operativo en %s.", world_->provinces[pid].name.c_str());
    } else if (kind == InfrastructureType::Harbor) {
        if (!pi.harbor_building || pi.harbor_token != ev.payload_b) {
            return;
        }
        pi.harbor_building = false;
        pi.harbor_event_id = simulation::kInvalidEventId;
        pi.has_harbor = true;
        ++diagnostics_.harbors_built;
        set_status_message("Puerto operativo en %s.", world_->provinces[pid].name.c_str());
    }
}

void MilitarySystem::trigger_neutral_trespass_if_needed(
    std::uint8_t invader_nation,
    std::uint16_t province_id) noexcept {
    if (world_ == nullptr || province_id >= world_->provinces.size()) {
        return;
    }
    const std::uint8_t owner = world_->provinces[province_id].nation_id;
    if (owner >= world_->nations.size() || owner == invader_nation) {
        return;
    }
    if (!can_nation_transit(invader_nation, owner) && trespass_fn_ != nullptr) {
        trespass_fn_(trespass_ctx_, invader_nation, owner, province_id);
        ++diagnostics_.neutral_trespass_wars;
        set_status_message("¡Guerra sorpresa por cruce fronterizo en %s!",
                           world_->provinces[province_id].name.c_str());
    }
}

// ============================================================================
// Combate, bombardeo a distancia y retirada
// ============================================================================

core::Error MilitarySystem::issue_ranged_attack(
    std::uint32_t attacker_army_id,
    std::uint16_t target_province,
    std::uint32_t* out_battle_id) noexcept {
    if (world_ == nullptr || sim_ == nullptr) {
        return core::Error::make(core::ErrorCode::NotInitialized, "Sistema militar no inicializado");
    }
    Army* atk = find_army_mut(attacker_army_id);
    if (atk == nullptr || !atk->is_alive()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Ejército atacante inválido");
    }
    if (target_province >= world_->provinces.size()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Provincia objetivo inválida");
    }
    const std::int32_t range_hops = army_max_range_hops(config_, *atk);
    if (range_hops <= 0) {
        return core::Error::make(core::ErrorCode::InvalidState, "El ejército no tiene unidades con alcance");
    }

    // Comprobar alcance por saltos en grafo o distancia para aéreo/naval.
    bool in_range = (atk->location_province == target_province);
    if (!in_range && atk->domain == UnitDomain::Air) {
        in_range = province_dist_px(*world_, atk->location_province, target_province) <=
                   static_cast<float>(config_.max_air_hop_distance_px);
    } else if (!in_range && atk->domain == UnitDomain::Naval) {
        float ax = 0.0f;
        float ay = 0.0f;
        army_world_position(*atk, sim_->current_time(), ax, ay);
        const float dx = world_->provinces[target_province].center_x - ax;
        const float dy = world_->provinces[target_province].center_y - ay;
        const float d = std::sqrt(dx * dx + dy * dy);
        in_range = d <= static_cast<float>(config_.max_naval_hop_distance_px) * 0.7f;
    } else if (!in_range) {
        std::vector<int> dist(world_->provinces.size(), -1);
        std::queue<std::uint16_t> q;
        dist[atk->location_province] = 0;
        q.push(atk->location_province);
        while (!q.empty()) {
            const std::uint16_t u = q.front();
            q.pop();
            if (dist[u] >= range_hops) continue;
            for (const auto& nb : world_->provinces[u].neighbors) {
                if (dist[nb.province_id] == -1) {
                    dist[nb.province_id] = dist[u] + 1;
                    if (nb.province_id == target_province) {
                        in_range = true;
                        break;
                    }
                    q.push(nb.province_id);
                }
            }
            if (in_range) break;
        }
    }

    if (!in_range) {
        return core::Error::make(core::ErrorCode::InvalidState, "Objetivo fuera de alcance");
    }

    Army* def = nullptr;
    for (Army& cand : armies_) {
        if (cand.is_alive() && cand.location_province == target_province &&
            are_nations_hostile(atk->owner_nation, cand.owner_nation)) {
            def = &cand;
            break;
        }
    }
    if (def == nullptr) {
        return core::Error::make(core::ErrorCode::InvalidState, "No hay fuerzas enemigas en la provincia objetivo");
    }

    const std::uint32_t bid = next_battle_id_++;
    const simulation::WorldTime now = sim_->current_time();
    const ArmyStrengthBreakdown ab = evaluate_army_strength(atk->id, true, target_province);
    const TerrainModifier tm = terrain_modifier_for_province(target_province);

    std::int32_t atk_power = ab.effective_attack;
    if (def->domain == UnitDomain::Air) {
        std::int32_t aa_bonus = 0;
        for (const UnitGroup& g : atk->units) {
            aa_bonus = std::max(aa_bonus, unit_def(config_, g.type).air_attack_bonus_pct);
        }
        atk_power = (atk_power * (100 + aa_bonus)) / 100;
    }

    const std::int32_t var_pct = config_.combat_variance_pct;
    const std::int32_t roll = static_cast<std::int32_t>(
        sim_->rng().next_bounded(static_cast<std::uint32_t>(var_pct * 2 + 1))) - var_pct;

    std::int32_t damage = (atk_power * config_.damage_scale_pct) / 100;
    damage = (damage * (100 + roll)) / 100;
    damage = (damage * 100) / std::max<std::int32_t>(50, tm.ranged_defense_pct);
    damage = std::max<std::int32_t>(8, damage);

    BattleReport rep = {};
    rep.battle_id = bid;
    rep.province_id = atk->location_province;
    rep.target_province_id = target_province;
    rep.domain = atk->domain;
    rep.is_ranged_strike = true;
    rep.attacker_nation = atk->owner_nation;
    rep.defender_nation = def->owner_nation;
    rep.attacker_army_id = atk->id;
    rep.defender_army_id = def->id;
    rep.start_time = now;
    rep.end_time = now;
    rep.rounds = 1;
    rep.terrain = terrain_profile_[target_province].primary_terrain;
    rep.defender_bonus_pct = tm.ranged_defense_pct - 100;
    rep.attacker_morale_start = atk->morale;
    rep.defender_morale_start = def->morale;
    rep.outcome = BattleOutcome::RangedBombardment;

    if (def->domain == UnitDomain::Naval &&
        (def->amphibious_state == AmphibiousState::Landing ||
         def->amphibious_state == AmphibiousState::PreparingLanding)) {
        damage = (damage * (100 + config_.landing_defender_vulnerability_pct)) / 100;
    }

    const bool def_had_cargo = def->is_carrying_troops();
    apply_damage_to_army(*def, damage, rep.defender_losses);
    for (std::size_t i = 0; i < kUnitTypeCount; ++i) {
        rep.defender_total_lost += rep.defender_losses[i];
    }
    if (def_had_cargo) {
        if (!def->is_alive()) {
            rep.embarked_casualties += apply_sinking_casualties(
                *def, config_.sinking_cargo_loss_pct, target_province);
        } else {
            apply_damage_to_embarked_cargo(*def, damage);
        }
    }
    def->morale = clamp_i32(def->morale - 4, 0, 100);
    if (!def->is_alive()) {
        cancel_ops_for_fleet(def->id);
        rep.outcome = BattleOutcome::AttackerVictory;
        sync_all_nation_upkeep();
    }

    record_battle_report(rep);
    ++diagnostics_.ranged_strikes;
    if (out_battle_id != nullptr) {
        *out_battle_id = bid;
    }
    set_status_message("Bombardeo sobre %s (%d bajas enemigas).",
                       world_->provinces[target_province].name.c_str(),
                       rep.defender_total_lost);
    return core::Error::ok();
}

std::uint16_t MilitarySystem::find_friendly_retreat_province(const Army& army) const noexcept {
    if (world_ == nullptr) {
        return world::kNoProvince;
    }
    if (army.domain == UnitDomain::Naval) {
        if (army.naval_node_id == kInvalidNavalNode) {
            return world::kNoProvince;
        }
        float best_dist = std::numeric_limits<float>::max();
        std::uint16_t best_pid = world::kNoProvince;
        std::vector<std::uint32_t> tmp;
        for (std::uint16_t pid : world_->nations[army.owner_nation].provinces) {
            if (pid >= world_->provinces.size() || !world_->provinces[pid].is_coastal) continue;
            if (pid == army.location_province) continue;
            float d = 0.0f;
            if (naval_graph_.find_path_to_province(army.naval_node_id, pid, tmp, d) && d < best_dist) {
                best_dist = d;
                best_pid = pid;
            }
        }
        return best_pid;
    }
    if (army.location_province >= world_->provinces.size()) {
        return world::kNoProvince;
    }
    const world::Province& loc = world_->provinces[army.location_province];
    if (army.origin_province != army.location_province &&
        army.origin_province < world_->provinces.size() &&
        world_->provinces[army.origin_province].nation_id == army.owner_nation) {
        return army.origin_province;
    }
    for (const world::ProvinceNeighbor& nb : loc.neighbors) {
        if (nb.province_id >= world_->provinces.size()) continue;
        if (world_->provinces[nb.province_id].nation_id != army.owner_nation) continue;
        return nb.province_id;
    }
    return world::kNoProvince;
}

core::Error MilitarySystem::order_retreat(
    std::uint32_t army_id,
    std::uint16_t retreat_province) noexcept {
    Army* army = find_army_mut(army_id);
    if (army == nullptr || !army->is_alive()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Ejército no válido");
    }
    const std::uint16_t dest = (retreat_province != world::kNoProvince)
                                   ? retreat_province
                                   : find_friendly_retreat_province(*army);
    if (dest == world::kNoProvince || dest >= world_->provinces.size()) {
        return core::Error::make(core::ErrorCode::InvalidState, "No hay provincia aliada de retirada");
    }
    if (army->domain == UnitDomain::Naval && !world_->provinces[dest].is_coastal) {
        return core::Error::make(core::ErrorCode::InvalidState, "Retirada naval requiere costa");
    }

    // Cerrar batalla activa si existía.
    if (army->active_battle_id != kInvalidMilitaryId) {
        const std::uint32_t bid = army->active_battle_id;
        for (std::size_t i = 0; i < active_battles_.size(); ++i) {
            if (active_battles_[i].battle_id == bid) {
                ActiveBattle b = active_battles_[i];
                const bool was_attacker = (b.attacker_army_id == army_id);
                Army* other = find_army_mut(was_attacker ? b.defender_army_id : b.attacker_army_id);
                if (other != nullptr) {
                    other->active_battle_id = kInvalidMilitaryId;
                    if (other->is_alive()) {
                        other->state = OperationalState::Active;
                        other->morale = clamp_i32(other->morale + config_.victory_morale_gain, 0, 100);
                    }
                }
                BattleReport rep = {};
                rep.battle_id = b.battle_id;
                rep.province_id = b.province_id;
                rep.target_province_id = b.province_id;
                rep.domain = b.domain;
                rep.attacker_nation = b.attacker_nation;
                rep.defender_nation = b.defender_nation;
                rep.attacker_army_id = b.attacker_army_id;
                rep.defender_army_id = b.defender_army_id;
                rep.start_time = b.start_time;
                rep.end_time = sim_->current_time();
                rep.rounds = b.rounds;
                rep.terrain = b.terrain;
                rep.defender_bonus_pct = b.defender_bonus_pct;
                rep.attacker_morale_start = b.attacker_morale_start;
                rep.defender_morale_start = b.defender_morale_start;
                rep.attacker_losses = b.attacker_losses;
                rep.defender_losses = b.defender_losses;
                for (std::size_t k = 0; k < kUnitTypeCount; ++k) {
                    rep.attacker_total_lost += b.attacker_losses[k];
                    rep.defender_total_lost += b.defender_losses[k];
                }
                rep.outcome = was_attacker ? BattleOutcome::AttackerRetreat : BattleOutcome::DefenderRetreat;
                record_battle_report(rep);
                ++diagnostics_.battles_finished;
                active_battles_.erase(active_battles_.begin() + static_cast<std::ptrdiff_t>(i));
                break;
            }
        }
        army->active_battle_id = kInvalidMilitaryId;
    }

    cancel_move_order(army_id);
    if (army->amphibious_state == AmphibiousState::Landing ||
        army->amphibious_state == AmphibiousState::PreparingLanding ||
        army->amphibious_state == AmphibiousState::PreparingEmbark) {
        cancel_amphibious_operation(army_id);
    }
    army->morale = clamp_i32(army->morale - 6, 0, 100);
    army->organization = clamp_i32(army->organization - 10, 0, 100);
    army->origin_province = army->location_province;
    army->destination_province = dest;
    if (army->domain == UnitDomain::Naval) {
        std::vector<std::uint32_t> nodes;
        float dist = 0.0f;
        if (!naval_graph_.find_path_to_province(army->naval_node_id, dest, nodes, dist) || nodes.size() < 2U) {
            return core::Error::make(core::ErrorCode::InvalidState,
                                     "Sin ruta marítima disponible para la retirada naval");
        }
        army->route.clear();
        army->route_index = 0;
        army->naval_route = std::move(nodes);
        army->naval_route_index = 0;
    } else {
        army->route = {dest};
        army->route_index = 0;
    }
    army->state = OperationalState::Retreating;
    schedule_next_move_hop(*army, sim_->current_time());
    ++diagnostics_.retreats_triggered;
    set_status_message("%s se retira hacia %s.",
                       army->name.c_str(),
                       world_->provinces[dest].name.c_str());
    return core::Error::ok();
}

// ============================================================================
// Despacho de eventos discretos
// ============================================================================

void MilitarySystem::handle_production_complete(
    const simulation::SimulationEvent& ev,
    simulation::WorldTime /*now*/) {
    const std::uint32_t oid = static_cast<std::uint32_t>(ev.payload_a);
    for (std::size_t i = 0; i < production_orders_.size(); ++i) {
        if (production_orders_[i].order_id == oid) {
            const ProductionOrder ord = production_orders_[i];
            production_orders_.erase(production_orders_.begin() + static_cast<std::ptrdiff_t>(i));
            // Si hay un ejército del mismo propietario/dominio en la provincia, agrupar automáticamente.
            std::uint32_t target_id = kInvalidMilitaryId;
            const UnitDomain dom = unit_def(config_, ord.unit_type).domain;
            for (const Army& a : armies_) {
                if (a.is_alive() && a.owner_nation == ord.nation_id &&
                    a.location_province == ord.province_id && a.domain == dom &&
                    a.active_battle_id == kInvalidMilitaryId) {
                    target_id = a.id;
                    break;
                }
            }
            std::uint32_t spawned_id = kInvalidMilitaryId;
            if (spawn_units_direct(ord.nation_id, ord.province_id, ord.unit_type, ord.quantity, &spawned_id).is_ok()) {
                if (target_id != kInvalidMilitaryId && spawned_id != kInvalidMilitaryId) {
                    merge_armies(target_id, spawned_id);
                }
                set_status_message("Reclutamiento completado: %d %s.",
                                   ord.quantity, unit_def(config_, ord.unit_type).name_es);
            }
            return;
        }
    }
}

void MilitarySystem::start_battle(
    std::uint32_t attacker_army_id,
    std::uint32_t defender_army_id,
    std::uint16_t province_id,
    simulation::WorldTime now,
    bool is_amphibious_assault) {
    Army* atk = find_army_mut(attacker_army_id);
    Army* def = find_army_mut(defender_army_id);
    if (atk == nullptr || def == nullptr || !atk->is_alive() || !def->is_alive()) {
        return;
    }
    if (def->amphibious_state == AmphibiousState::PreparingEmbark) {
        cancel_amphibious_operation(def->id);
    }
    const TerrainModifier tm = terrain_modifier_for_province(province_id);

    ActiveBattle b = {};
    b.battle_id = next_battle_id_++;
    b.province_id = province_id;
    b.attacker_army_id = atk->id;
    b.defender_army_id = def->id;
    b.attacker_nation = atk->owner_nation;
    b.defender_nation = def->owner_nation;
    b.domain = atk->domain;
    b.terrain = (province_id < terrain_profile_.size())
                    ? terrain_profile_[province_id].primary_terrain
                    : TerrainType::Coast;
    b.defender_bonus_pct = tm.defender_power_pct - 100;
    b.rounds = 0;
    b.round_token = 1;
    b.start_time = now;
    b.attacker_morale_start = atk->morale;
    b.defender_morale_start = def->morale;
    b.is_amphibious_assault = is_amphibious_assault;
    b.target_is_landing = (def->amphibious_state == AmphibiousState::Landing ||
                           def->amphibious_state == AmphibiousState::PreparingLanding);
    b.next_event_id = sim_->schedule_in(
        config_.combat_round_seconds,
        kMilitaryCombatTickEvent,
        kMilitarySubsystemId,
        30,
        static_cast<std::uint64_t>(b.battle_id),
        b.round_token,
        "Ronda de combate");

    atk->active_battle_id = b.battle_id;
    def->active_battle_id = b.battle_id;
    stop_forced_march_internal(*atk);
    stop_forced_march_internal(*def);
    atk->state = OperationalState::InCombat;
    def->state = OperationalState::InCombat;
    if (atk->move_event_id != simulation::kInvalidEventId) {
        sim_->cancel_event(atk->move_event_id);
        atk->move_event_id = simulation::kInvalidEventId;
    }
    if (def->move_event_id != simulation::kInvalidEventId) {
        sim_->cancel_event(def->move_event_id);
        def->move_event_id = simulation::kInvalidEventId;
    }

    active_battles_.push_back(b);
    ++diagnostics_.battles_started;
    set_status_message("Combate iniciado en %s (%s vs %s).",
                       (province_id < world_->provinces.size()) ? world_->provinces[province_id].name.c_str() : "alta mar",
                       atk->name.c_str(),
                       def->name.c_str());
}

void MilitarySystem::handle_move_arrive(
    const simulation::SimulationEvent& ev,
    simulation::WorldTime now) {
    const std::uint32_t army_id = static_cast<std::uint32_t>(ev.payload_a);
    const std::int64_t token = ev.payload_b;
    Army* army = find_army_mut(army_id);
    if (army == nullptr || !army->is_alive() || army->move_token != token) {
        return;
    }
    army->move_event_id = simulation::kInvalidEventId;

    if (army->domain == UnitDomain::Naval) {
        if (army->naval_route_index + 1U >= army->naval_route.size()) {
            army->state = OperationalState::Active;
            return;
        }
        ++army->naval_route_index;
        const std::uint32_t arrived_node_id = army->naval_route[army->naval_route_index];
        const NavalNode* node = naval_graph_.node(arrived_node_id);
        if (node == nullptr) {
            army->naval_route.clear();
            army->naval_route_index = 0;
            army->state = OperationalState::Active;
            return;
        }
        army->origin_province = army->location_province;
        army->naval_node_id = arrived_node_id;
        army->nav_x = node->x;
        army->nav_y = node->y;
        army->hop_start_x = node->x;
        army->hop_start_y = node->y;
        army->hop_end_x = node->x;
        army->hop_end_y = node->y;
        army->location_province = node->province_id; // kNoProvince en alta mar
        army->isolated = false;

        // Combate naval únicamente si otra flota enemiga está en el mismo nodo o a <= 14px sobre agua.
        std::uint32_t enemy_id = kInvalidMilitaryId;
        for (const Army& cand : armies_) {
            if (cand.is_alive() && cand.id != army->id &&
                are_nations_hostile(army->owner_nation, cand.owner_nation) &&
                cand.domain == UnitDomain::Naval &&
                cand.active_battle_id == kInvalidMilitaryId) {
                const float dx = cand.nav_x - army->nav_x;
                const float dy = cand.nav_y - army->nav_y;
                if (cand.naval_node_id == arrived_node_id || (dx * dx + dy * dy) <= 14.0f * 14.0f) {
                    enemy_id = cand.id;
                    break;
                }
            }
        }
        if (enemy_id != kInvalidMilitaryId && army->state != OperationalState::Retreating) {
            start_battle(army->id, enemy_id, node->province_id, now);
            return;
        }

        if (army->naval_route_index + 1U < army->naval_route.size()) {
            schedule_next_move_hop(*army, now);
        } else {
            army->naval_route.clear();
            army->naval_route_index = 0;
            army->destination_province = world::kNoProvince;
            army->state = OperationalState::Active;
            ++diagnostics_.moves_completed;
            if (node->province_id != world::kNoProvince && node->province_id < world_->provinces.size()) {
                set_status_message("%s atracó en puerto de %s.",
                                   army->name.c_str(),
                                   world_->provinces[node->province_id].name.c_str());
            } else {
                set_status_message("%s alcanzó zona marítima #%u.",
                                   army->name.c_str(),
                                   static_cast<unsigned>(node->sea_zone_id));
            }
        }
        return;
    }

    if (army->route_index >= army->route.size()) {
        army->state = OperationalState::Active;
        return;
    }

    const std::uint16_t arrived_pid = army->route[army->route_index];
    army->origin_province = army->location_province;
    army->location_province = arrived_pid;
    ++army->route_index;
    army->isolated = is_province_isolated(arrived_pid, army->owner_nation);

    // Cruce de frontera hacia nación neutral sin derecho de paso dispara guerra sorpresa.
    if (army->domain == UnitDomain::Land && army->state != OperationalState::Retreating) {
        trigger_neutral_trespass_if_needed(army->owner_nation, arrived_pid);
    }

    // Detectar si existe ejército enemigo del mismo dominio en la provincia alcanzada.
    std::uint32_t enemy_id = kInvalidMilitaryId;
    for (const Army& cand : armies_) {
        if (cand.is_alive() && cand.id != army->id &&
            cand.location_province == arrived_pid &&
            are_nations_hostile(army->owner_nation, cand.owner_nation) &&
            cand.domain == army->domain &&
            cand.active_battle_id == kInvalidMilitaryId) {
            enemy_id = cand.id;
            break;
        }
    }

    if (enemy_id != kInvalidMilitaryId && army->state != OperationalState::Retreating) {
        start_battle(army->id, enemy_id, arrived_pid, now);
        return;
    }

    // Si es fuerza terrestre y la provincia es enemiga sin defensores, ocupar territorio.
    if (army->domain == UnitDomain::Land &&
        are_nations_hostile(army->owner_nation, world_->provinces[arrived_pid].nation_id) &&
        army->state != OperationalState::Retreating) {
        occupy_province(arrived_pid, army->owner_nation, army->id, kInvalidMilitaryId, now);
        army->isolated = is_province_isolated(arrived_pid, army->owner_nation);
    }

    if (army->route_index < army->route.size()) {
        schedule_next_move_hop(*army, now);
    } else {
        stop_forced_march_internal(*army);
        army->route.clear();
        army->route_index = 0;
        army->destination_province = world::kNoProvince;
        army->state = OperationalState::Active;
        ++diagnostics_.moves_completed;
        set_status_message("%s llegó a %s.",
                           army->name.c_str(),
                           world_->provinces[arrived_pid].name.c_str());
    }
}

void MilitarySystem::apply_damage_to_army(
    Army& army,
    std::int32_t total_damage,
    std::array<std::int32_t, kUnitTypeCount>& out_losses) noexcept {
    if (total_damage <= 0 || !army.is_alive()) {
        return;
    }
    const std::int32_t total_hp = std::max<std::int32_t>(1, army.total_hp());
    std::int32_t remaining = total_damage;

    for (std::size_t i = 0; i < army.units.size() && remaining > 0; ++i) {
        UnitGroup& g = army.units[i];
        if (g.quantity <= 0 || g.hp_total <= 0) {
            continue;
        }
        const std::int32_t share = (i + 1U == army.units.size())
                                       ? remaining
                                       : std::max<std::int32_t>(1, static_cast<std::int32_t>(
                                             (static_cast<std::int64_t>(total_damage) * g.hp_total) / total_hp));
        const std::int32_t applied = std::min(g.hp_total, share);
        g.hp_total -= applied;
        remaining -= applied;

        const std::int32_t max_hp = std::max<std::int32_t>(1, unit_def(config_, g.type).max_hp);
        const std::int32_t alive_qty = (g.hp_total <= 0) ? 0 : (g.hp_total + max_hp - 1) / max_hp;
        const std::int32_t lost = std::max<std::int32_t>(0, g.quantity - alive_qty);
        if (lost > 0) {
            g.quantity = alive_qty;
            out_losses[static_cast<std::size_t>(g.type)] += lost;
            army.total_losses += lost;
            diagnostics_.total_units_destroyed += static_cast<std::uint64_t>(lost);
        }
    }
    cleanup_destroyed_units(army);
    if (!army.is_alive()) {
        army.state = OperationalState::Destroyed;
        army.active_battle_id = kInvalidMilitaryId;
    }
}

void MilitarySystem::cleanup_destroyed_units(Army& army) noexcept {
    army.units.erase(
        std::remove_if(army.units.begin(), army.units.end(),
                       [](const UnitGroup& g) { return g.quantity <= 0 || g.hp_total <= 0; }),
        army.units.end());
}

void MilitarySystem::handle_combat_tick(
    const simulation::SimulationEvent& ev,
    simulation::WorldTime now) {
    const std::uint32_t bid = static_cast<std::uint32_t>(ev.payload_a);
    const std::int64_t tok = ev.payload_b;

    std::size_t b_idx = active_battles_.size();
    for (std::size_t i = 0; i < active_battles_.size(); ++i) {
        if (active_battles_[i].battle_id == bid && active_battles_[i].round_token == tok) {
            b_idx = i;
            break;
        }
    }
    if (b_idx >= active_battles_.size()) {
        return;
    }

    ActiveBattle b = active_battles_[b_idx];
    Army* atk = find_army_mut(b.attacker_army_id);
    Army* def = find_army_mut(b.defender_army_id);
    if (atk == nullptr || def == nullptr || !atk->is_alive() || !def->is_alive()) {
        active_battles_.erase(active_battles_.begin() + static_cast<std::ptrdiff_t>(b_idx));
        return;
    }

    ++b.rounds;
    const ArmyStrengthBreakdown ab = evaluate_army_strength(atk->id, true, b.province_id);
    const ArmyStrengthBreakdown db = evaluate_army_strength(def->id, false, b.province_id);

    std::int32_t atk_eff = ab.effective_attack;
    std::int32_t def_eff = db.effective_defense;

    // Penalización anfibia al atacar costa defendida o isla.
    const ProvinceTerrainInfo* ti = province_terrain(b.province_id);
    if (b.is_amphibious_assault) {
        atk_eff = (atk_eff * config_.landing_attacker_power_pct) / 100;
    } else if (b.domain == UnitDomain::Land && ti != nullptr && (ti->flags & kTerrainIsland) != 0U) {
        atk_eff = (atk_eff * (100 - config_.amphibious_penalty_pct)) / 100;
    }
    // Ventajas antiaérea y antisubmarina.
    if (def->domain == UnitDomain::Air) {
        std::int32_t aa = 0;
        for (const UnitGroup& g : atk->units) aa = std::max(aa, unit_def(config_, g.type).air_attack_bonus_pct);
        atk_eff = (atk_eff * (100 + aa)) / 100;
    }
    if (army_is_submarine_only(*def)) {
        std::int32_t asw = 0;
        for (const UnitGroup& g : atk->units) asw = std::max(asw, unit_def(config_, g.type).anti_sub_bonus_pct);
        atk_eff = (atk_eff * (100 + asw)) / 100;
    }
    if (army_is_submarine_only(*atk)) {
        std::int32_t asw = 0;
        for (const UnitGroup& g : def->units) asw = std::max(asw, unit_def(config_, g.type).anti_sub_bonus_pct);
        def_eff = (def_eff * (100 + asw)) / 100;
    }

    const std::int32_t var_pct = config_.combat_variance_pct;
    const std::int32_t r_atk = static_cast<std::int32_t>(
        sim_->rng().next_bounded(static_cast<std::uint32_t>(var_pct * 2 + 1))) - var_pct;
    const std::int32_t r_def = static_cast<std::int32_t>(
        sim_->rng().next_bounded(static_cast<std::uint32_t>(var_pct * 2 + 1))) - var_pct;

    std::int32_t dmg_to_def = std::max<std::int32_t>(
        6, ((atk_eff * config_.damage_scale_pct) / 100 * (100 + r_atk)) / 100);
    const std::int32_t dmg_to_atk = std::max<std::int32_t>(
        6, ((def_eff * config_.damage_scale_pct) / 100 * (100 + r_def)) / 100);

    if (b.target_is_landing) {
        dmg_to_def = (dmg_to_def * (100 + config_.landing_defender_vulnerability_pct)) / 100;
    }

    const bool def_had_cargo = def->is_carrying_troops();
    const bool atk_had_cargo = atk->is_carrying_troops();
    std::int32_t embarked_casualties = 0;

    apply_damage_to_army(*def, dmg_to_def, b.defender_losses);
    apply_damage_to_army(*atk, dmg_to_atk, b.attacker_losses);

    if (def_had_cargo) {
        if (!def->is_alive()) {
            cancel_ops_for_fleet(def->id);
            embarked_casualties += apply_sinking_casualties(
                *def, config_.sinking_cargo_loss_pct, b.province_id);
        } else {
            apply_damage_to_embarked_cargo(*def, dmg_to_def);
        }
    }
    if (atk_had_cargo) {
        if (!atk->is_alive()) {
            cancel_ops_for_fleet(atk->id);
            embarked_casualties += apply_sinking_casualties(
                *atk, config_.sinking_cargo_loss_pct, b.province_id);
        } else {
            apply_damage_to_embarked_cargo(*atk, dmg_to_atk);
        }
    }

    atk->morale = clamp_i32(atk->morale - config_.morale_loss_per_round - (atk->isolated ? config_.isolation_morale_penalty : 0), 0, 100);
    def->morale = clamp_i32(def->morale - config_.morale_loss_per_round - (def->isolated ? config_.isolation_morale_penalty : 0), 0, 100);
    atk->organization = clamp_i32(atk->organization - 2, 0, 100);
    def->organization = clamp_i32(def->organization - 2, 0, 100);

    BattleOutcome outcome = BattleOutcome::Ongoing;
    if (!atk->is_alive() && !def->is_alive()) {
        outcome = BattleOutcome::MutualExhaustion;
    } else if (!def->is_alive()) {
        outcome = BattleOutcome::AttackerVictory;
    } else if (!atk->is_alive()) {
        outcome = BattleOutcome::DefenderVictory;
    } else if (def->morale <= config_.retreat_morale_threshold &&
               find_friendly_retreat_province(*def) != world::kNoProvince) {
        outcome = BattleOutcome::DefenderRetreat;
    } else if (atk->morale <= config_.retreat_morale_threshold &&
               find_friendly_retreat_province(*atk) != world::kNoProvince) {
        outcome = BattleOutcome::AttackerRetreat;
    } else if (b.rounds >= 48) {
        outcome = BattleOutcome::MutualExhaustion;
    }

    if (outcome == BattleOutcome::Ongoing) {
        ++b.round_token;
        b.next_event_id = sim_->schedule_in(
            config_.combat_round_seconds,
            kMilitaryCombatTickEvent,
            kMilitarySubsystemId,
            30,
            static_cast<std::uint64_t>(b.battle_id),
            b.round_token,
            "Ronda de combate");
        active_battles_[b_idx] = b;
        return;
    }

    // Finalizar batalla y generar informe.
    atk->active_battle_id = kInvalidMilitaryId;
    def->active_battle_id = kInvalidMilitaryId;
    active_battles_.erase(active_battles_.begin() + static_cast<std::ptrdiff_t>(b_idx));

    if (atk->is_alive()) {
        atk->experience = clamp_i32(atk->experience + 2, 0, 100);
        for (UnitGroup& g : atk->units) g.experience = clamp_i32(g.experience + 2, 0, 100);
    }
    if (def->is_alive()) {
        def->experience = clamp_i32(def->experience + 2, 0, 100);
        for (UnitGroup& g : def->units) g.experience = clamp_i32(g.experience + 2, 0, 100);
    }

    bool captured = false;
    if (outcome == BattleOutcome::AttackerVictory || outcome == BattleOutcome::DefenderRetreat) {
        atk->morale = clamp_i32(atk->morale + config_.victory_morale_gain, 0, 100);
        if (atk->is_alive()) {
            atk->state = OperationalState::Active;
        }
        if (outcome == BattleOutcome::DefenderRetreat && def->is_alive()) {
            cancel_amphibious_operation(def->id);
            const std::uint16_t ret_pid = find_friendly_retreat_province(*def);
            if (ret_pid != world::kNoProvince) {
                def->origin_province = def->location_province;
                def->destination_province = ret_pid;
                if (def->domain == UnitDomain::Naval) {
                    std::vector<std::uint32_t> nodes;
                    float dist = 0.0f;
                    if (naval_graph_.find_path_to_province(def->naval_node_id, ret_pid, nodes, dist) &&
                        nodes.size() >= 2U) {
                        def->route.clear();
                        def->route_index = 0;
                        def->naval_route = std::move(nodes);
                        def->naval_route_index = 0;
                        def->state = OperationalState::Retreating;
                        schedule_next_move_hop(*def, now);
                        ++diagnostics_.retreats_triggered;
                    }
                } else {
                    def->route = {ret_pid};
                    def->route_index = 0;
                    def->state = OperationalState::Retreating;
                    schedule_next_move_hop(*def, now);
                    ++diagnostics_.retreats_triggered;
                }
            }
        }
        if (atk->domain == UnitDomain::Land &&
            b.province_id < world_->provinces.size() &&
            are_nations_hostile(atk->owner_nation, world_->provinces[b.province_id].nation_id)) {
            occupy_province(b.province_id, atk->owner_nation, atk->id, b.battle_id, now);
            captured = true;
        }
        if (atk->is_alive() && atk->domain == UnitDomain::Naval &&
            atk->naval_route_index + 1U < atk->naval_route.size()) {
            schedule_next_move_hop(*atk, now);
        } else if (atk->is_alive() && atk->route_index < atk->route.size()) {
            schedule_next_move_hop(*atk, now);
        } else if (atk->is_alive()) {
            atk->route.clear();
            atk->naval_route.clear();
            atk->destination_province = world::kNoProvince;
        }
    } else if (outcome == BattleOutcome::DefenderVictory || outcome == BattleOutcome::AttackerRetreat) {
        def->morale = clamp_i32(def->morale + config_.victory_morale_gain, 0, 100);
        if (def->is_alive()) {
            def->state = OperationalState::Active;
        }
        if (outcome == BattleOutcome::AttackerRetreat && atk->is_alive()) {
            cancel_amphibious_operation(atk->id);
            const std::uint16_t ret_pid = find_friendly_retreat_province(*atk);
            if (ret_pid != world::kNoProvince) {
                atk->origin_province = atk->location_province;
                atk->destination_province = ret_pid;
                if (atk->domain == UnitDomain::Naval) {
                    std::vector<std::uint32_t> nodes;
                    float dist = 0.0f;
                    if (naval_graph_.find_path_to_province(atk->naval_node_id, ret_pid, nodes, dist) &&
                        nodes.size() >= 2U) {
                        atk->route.clear();
                        atk->route_index = 0;
                        atk->naval_route = std::move(nodes);
                        atk->naval_route_index = 0;
                        atk->state = OperationalState::Retreating;
                        schedule_next_move_hop(*atk, now);
                        ++diagnostics_.retreats_triggered;
                    }
                } else {
                    atk->route = {ret_pid};
                    atk->route_index = 0;
                    atk->state = OperationalState::Retreating;
                    schedule_next_move_hop(*atk, now);
                    ++diagnostics_.retreats_triggered;
                }
            }
        }
    } else {
        if (atk->is_alive()) atk->state = OperationalState::OutOfCombat;
        if (def->is_alive()) def->state = OperationalState::OutOfCombat;
    }

    BattleReport rep = {};
    rep.battle_id = b.battle_id;
    rep.province_id = b.province_id;
    rep.target_province_id = b.province_id;
    rep.domain = b.domain;
    rep.attacker_nation = b.attacker_nation;
    rep.defender_nation = b.defender_nation;
    rep.attacker_army_id = b.attacker_army_id;
    rep.defender_army_id = b.defender_army_id;
    rep.start_time = b.start_time;
    rep.end_time = now;
    rep.rounds = b.rounds;
    rep.terrain = b.terrain;
    rep.defender_bonus_pct = b.defender_bonus_pct;
    rep.attacker_morale_start = b.attacker_morale_start;
    rep.defender_morale_start = b.defender_morale_start;
    rep.attacker_losses = b.attacker_losses;
    rep.defender_losses = b.defender_losses;
    for (std::size_t k = 0; k < kUnitTypeCount; ++k) {
        rep.attacker_total_lost += b.attacker_losses[k];
        rep.defender_total_lost += b.defender_losses[k];
    }
    rep.outcome = outcome;
    rep.province_captured = captured;
    rep.is_amphibious_assault = b.is_amphibious_assault;
    rep.embarked_casualties = embarked_casualties;

    record_battle_report(rep);
    sync_all_nation_upkeep();
    ++diagnostics_.battles_finished;
    set_status_message("%s en %s (%d r., %d/%d bajas).",
                       battle_outcome_es(outcome),
                       (b.province_id < world_->provinces.size()) ? world_->provinces[b.province_id].name.c_str() : "alta mar",
                       b.rounds,
                       rep.attacker_total_lost,
                       rep.defender_total_lost);
}

void MilitarySystem::occupy_province(
    std::uint16_t province_id,
    std::uint8_t new_owner,
    std::uint32_t army_id,
    std::uint32_t battle_id,
    simulation::WorldTime now) noexcept {
    if (world_ == nullptr || province_id >= world_->provinces.size() || new_owner >= world_->nations.size()) {
        return;
    }
    world::Province& prov = world_->provinces[province_id];
    const std::uint8_t prev_owner = prov.nation_id;
    if (prev_owner == new_owner) {
        return;
    }

    prov.nation_id = new_owner;
    if (prev_owner < world_->nations.size()) {
        auto& plist = world_->nations[prev_owner].provinces;
        plist.erase(std::remove(plist.begin(), plist.end(), province_id), plist.end());
    }
    auto& nlist = world_->nations[new_owner].provinces;
    if (std::find(nlist.begin(), nlist.end(), province_id) == nlist.end()) {
        nlist.push_back(province_id);
    }

    if (econ_ != nullptr) {
        econ_->transfer_province_owner(province_id, new_owner, now);
    }

    if (province_id < infra_.size()) {
        ProvinceInfrastructure& pi = infra_[province_id];
        if (pi.railroad_building) {
            if (pi.railroad_event_id != simulation::kInvalidEventId && sim_ != nullptr) {
                sim_->cancel_event(pi.railroad_event_id);
            }
            pi.railroad_building = false;
            pi.railroad_event_id = simulation::kInvalidEventId;
            ++pi.railroad_token;
        }
        if (pi.harbor_building) {
            if (pi.harbor_event_id != simulation::kInvalidEventId && sim_ != nullptr) {
                sim_->cancel_event(pi.harbor_event_id);
            }
            pi.harbor_building = false;
            pi.harbor_event_id = simulation::kInvalidEventId;
            ++pi.harbor_token;
        }
    }
    sync_all_nation_upkeep();

    TerritoryChangeRecord rec = {};
    rec.change_id = next_change_id_++;
    rec.world_time = now;
    rec.province_id = province_id;
    rec.previous_owner = prev_owner;
    rec.new_owner = new_owner;
    rec.army_id = army_id;
    rec.battle_id = battle_id;
    record_territory_change(rec);

    ++diagnostics_.occupations_completed;
    map_dirty_ = true;
    set_status_message("Provincia %s ocupada por %s.",
                       prov.name.c_str(),
                       world_->nations[new_owner].name.c_str());
}

void MilitarySystem::schedule_upkeep_cycle(simulation::WorldTime from_time) {
    if (sim_ == nullptr) {
        return;
    }
    const std::uint64_t cycle = next_upkeep_cycle_++;
    sim_->schedule_event(
        from_time + config_.upkeep_cycle_seconds,
        kMilitaryUpkeepCycleEvent,
        kMilitarySubsystemId,
        5,
        cycle,
        0,
        "Mantenimiento militar");
}

void MilitarySystem::handle_upkeep_cycle(
    const simulation::SimulationEvent& ev,
    simulation::WorldTime now) {
    const std::uint64_t cycle = ev.payload_a;
    if (cycle == last_upkeep_cycle_) {
        return;
    }
    last_upkeep_cycle_ = cycle;
    ++diagnostics_.upkeep_cycles;

    sync_all_nation_upkeep();

    for (std::size_t ni = 0; ni < world_->nations.size(); ++ni) {
        const std::uint8_t nid = static_cast<std::uint8_t>(ni);
        const economy::NationalEconomy* ne = econ_->nation_economy(nid);
        if (ne == nullptr) continue;

        bool has_shortage = false;
        for (std::size_t r = 0; r < economy::kResourceCount; ++r) {
            if (ne->military_upkeep[r] > 0 && ne->resources[r].stock <= 0) {
                has_shortage = true;
                break;
            }
        }
        if (has_shortage) {
            ++diagnostics_.upkeep_shortages;
        }

        for (Army& a : armies_) {
            if (!a.is_alive() || a.owner_nation != nid) continue;
            a.isolated = (a.domain == UnitDomain::Naval && a.location_province == world::kNoProvince)
                             ? false
                             : is_province_isolated(a.location_province, nid);

            if (has_shortage) {
                a.supply_pct = clamp_i32(a.supply_pct - 20, 20, 100);
                a.morale = clamp_i32(a.morale - config_.shortage_morale_penalty, 0, 100);
                if (config_.shortage_policy == UpkeepShortagePolicy::MoraleAndHpAttrition) {
                    std::array<std::int32_t, kUnitTypeCount> losses = {};
                    const std::int32_t attr_dmg = std::max<std::int32_t>(
                        1, (a.total_hp() * config_.shortage_hp_attrition_pct) / 100);
                    apply_damage_to_army(a, attr_dmg, losses);
                } else if (config_.shortage_policy == UpkeepShortagePolicy::ReduceEfficiency &&
                           a.active_battle_id == kInvalidMilitaryId) {
                    a.state = OperationalState::LowSupply;
                }
            } else {
                a.supply_pct = clamp_i32(a.supply_pct + 15, 0, 100);
                if (a.state == OperationalState::LowSupply) {
                    a.state = OperationalState::Active;
                }
                if (a.active_battle_id == kInvalidMilitaryId && !a.isolated) {
                    a.morale = clamp_i32(a.morale + config_.morale_recovery_per_day, 0, 100);
                    a.organization = clamp_i32(a.organization + config_.org_recovery_per_day, 0, 100);
                    if (a.state == OperationalState::OutOfCombat) {
                        a.state = OperationalState::Active;
                    }
                }
            }
        }
    }

    sync_all_nation_upkeep();
    schedule_upkeep_cycle(now);
}

// ============================================================================
// Consultas y utilidades
// ============================================================================

const Army* MilitarySystem::find_army(std::uint32_t army_id) const noexcept {
    for (const Army& a : armies_) {
        if (a.id == army_id) return &a;
    }
    return nullptr;
}

Army* MilitarySystem::find_army_mut(std::uint32_t army_id) noexcept {
    for (Army& a : armies_) {
        if (a.id == army_id) return &a;
    }
    return nullptr;
}

std::vector<std::uint32_t> MilitarySystem::armies_in_province(std::uint16_t province_id) const noexcept {
    std::vector<std::uint32_t> out;
    for (const Army& a : armies_) {
        if (a.is_alive() && a.location_province == province_id) {
            out.push_back(a.id);
        }
    }
    return out;
}

std::vector<std::uint32_t> MilitarySystem::armies_of_nation(std::uint8_t nation_id) const noexcept {
    std::vector<std::uint32_t> out;
    for (const Army& a : armies_) {
        if (a.is_alive() && a.owner_nation == nation_id) {
            out.push_back(a.id);
        }
    }
    return out;
}

bool MilitarySystem::is_province_isolated(std::uint16_t province_id, std::uint8_t nation_id) const noexcept {
    if (world_ == nullptr || province_id >= world_->provinces.size()) {
        return true;
    }
    const world::Province& p = world_->provinces[province_id];
    if (p.nation_id == nation_id) {
        for (const world::ProvinceNeighbor& nb : p.neighbors) {
            if (nb.province_id < world_->provinces.size() &&
                world_->provinces[nb.province_id].nation_id == nation_id) {
                return false;
            }
        }
        return !p.is_coastal; // Una isla o enclave costero conserva enlace marítimo básico
    }
    for (const world::ProvinceNeighbor& nb : p.neighbors) {
        if (nb.province_id < world_->provinces.size() &&
            world_->provinces[nb.province_id].nation_id == nation_id) {
            return false;
        }
    }
    return true;
}

void MilitarySystem::record_battle_report(const BattleReport& report) noexcept {
    battle_log_[battle_log_head_] = report;
    battle_log_head_ = (battle_log_head_ + 1U) % kBattleLogCapacity;
    if (battle_log_count_ < kBattleLogCapacity) {
        ++battle_log_count_;
    }
}

const BattleReport* MilitarySystem::recent_battle(std::size_t reverse_index) const noexcept {
    if (reverse_index >= battle_log_count_) {
        return nullptr;
    }
    const std::size_t idx = (battle_log_head_ + kBattleLogCapacity - 1U - reverse_index) % kBattleLogCapacity;
    return &battle_log_[idx];
}

void MilitarySystem::record_territory_change(const TerritoryChangeRecord& rec) noexcept {
    territory_log_[territory_log_head_] = rec;
    territory_log_head_ = (territory_log_head_ + 1U) % kTerritoryHistoryCapacity;
    if (territory_log_count_ < kTerritoryHistoryCapacity) {
        ++territory_log_count_;
    }
}

const TerritoryChangeRecord* MilitarySystem::recent_territory_change(std::size_t reverse_index) const noexcept {
    if (reverse_index >= territory_log_count_) {
        return nullptr;
    }
    const std::size_t idx = (territory_log_head_ + kTerritoryHistoryCapacity - 1U - reverse_index) % kTerritoryHistoryCapacity;
    return &territory_log_[idx];
}

// ============================================================================
// Transporte y desembarco anfibio
// ============================================================================

bool MilitarySystem::is_army_embarked(std::uint32_t army_id) const noexcept {
    if (army_id == kInvalidMilitaryId) {
        return false;
    }
    for (const Army& a : armies_) {
        if (!a.is_alive()) continue;
        for (const EmbarkedForce& ef : a.embarked_forces) {
            if (ef.army_id == army_id && ef.total_quantity() > 0) {
                return true;
            }
        }
    }
    return false;
}

std::uint32_t MilitarySystem::find_available_transport_in_province(
    std::uint8_t nation_id,
    std::uint16_t province_id) const noexcept {
    for (const Army& a : armies_) {
        if (!a.is_alive() || a.domain != UnitDomain::Naval ||
            a.owner_nation != nation_id || a.location_province != province_id) {
            continue;
        }
        if (a.active_battle_id != kInvalidMilitaryId ||
            a.amphibious_state == AmphibiousState::Landing ||
            a.amphibious_state == AmphibiousState::PreparingLanding) {
            continue;
        }
        if (a.transport_capacity_total(config_) > a.cargo_used(config_)) {
            return a.id;
        }
    }
    return kInvalidMilitaryId;
}

const AmphibiousOperation* MilitarySystem::find_amphibious_op_for_army(
    std::uint32_t army_id) const noexcept {
    for (const AmphibiousOperation& op : amphibious_ops_) {
        if (op.land_army_id == army_id || op.transport_army_id == army_id) {
            return &op;
        }
    }
    return nullptr;
}

core::Error MilitarySystem::order_embark(
    std::uint32_t land_army_id,
    std::uint32_t transport_army_id,
    UnitType type,
    std::int32_t quantity,
    std::uint32_t* out_op_id) noexcept {
    if (world_ == nullptr || sim_ == nullptr) {
        return core::Error::make(core::ErrorCode::NotInitialized, "Sistema militar no inicializado");
    }
    Army* land = find_army_mut(land_army_id);
    Army* fleet = find_army_mut(transport_army_id);
    if (land == nullptr || !land->is_alive() || land->domain != UnitDomain::Land) {
        ++diagnostics_.embark_rejected;
        return core::Error::make(core::ErrorCode::InvalidArgument, "Ejército terrestre no válido para embarque");
    }
    if (fleet == nullptr || !fleet->is_alive() || fleet->domain != UnitDomain::Naval) {
        ++diagnostics_.embark_rejected;
        return core::Error::make(core::ErrorCode::InvalidArgument, "Flota de transporte no válida");
    }
    if (land->owner_nation != fleet->owner_nation) {
        ++diagnostics_.embark_rejected;
        return core::Error::make(core::ErrorCode::InvalidState, "Solo se pueden embarcar tropas en flotas propias");
    }
    if (land->location_province != fleet->location_province) {
        ++diagnostics_.embark_rejected;
        return core::Error::make(core::ErrorCode::InvalidState, "Tropas y transporte deben estar en la misma costa");
    }
    const std::uint16_t pid = land->location_province;
    if (pid >= world_->provinces.size() || !world_->provinces[pid].is_coastal) {
        ++diagnostics_.embark_rejected;
        return core::Error::make(core::ErrorCode::InvalidState, "El embarque requiere una provincia costera");
    }
    if (!valid_docked_port(naval_graph_, *fleet, pid)) {
        ++diagnostics_.embark_rejected;
        return core::Error::make(core::ErrorCode::InvalidState, "La flota debe estar atracada en un puerto válido");
    }
    if (land->active_battle_id != kInvalidMilitaryId || fleet->active_battle_id != kInvalidMilitaryId) {
        ++diagnostics_.embark_rejected;
        return core::Error::make(core::ErrorCode::InvalidState, "No se puede embarcar durante un combate");
    }
    if (land->amphibious_state == AmphibiousState::PreparingEmbark) {
        ++diagnostics_.embark_rejected;
        return core::Error::make(core::ErrorCode::InvalidState, "El ejército ya está preparando embarque");
    }
    if (fleet->amphibious_state == AmphibiousState::Landing ||
        fleet->amphibious_state == AmphibiousState::PreparingLanding) {
        ++diagnostics_.embark_rejected;
        return core::Error::make(core::ErrorCode::InvalidState, "La flota está realizando un desembarco");
    }
    const std::int32_t total_cap = fleet->transport_capacity_total(config_);
    if (total_cap <= 0) {
        ++diagnostics_.embark_rejected;
        return core::Error::make(core::ErrorCode::InvalidState, "La flota no dispone de buques de transporte");
    }
    const std::int32_t free_cap = total_cap - fleet->cargo_used(config_);
    std::int32_t req_weight = 0;

    if (quantity < 0) {
        ++diagnostics_.embark_rejected;
        return core::Error::make(core::ErrorCode::InvalidArgument, "Cantidad de embarque inválida");
    } else if (quantity == 0) {
        for (const UnitGroup& g : land->units) {
            if (g.quantity <= 0 || g.hp_total <= 0) continue;
            const std::int32_t w = unit_def(config_, g.type).cargo_weight;
            if (w <= 0) {
                ++diagnostics_.embark_rejected;
                return core::Error::make(core::ErrorCode::InvalidState, "La unidad no es compatible con embarque");
            }
            req_weight += g.quantity * w;
        }
    } else {
        const std::int32_t w = unit_def(config_, type).cargo_weight;
        if (w <= 0) {
            ++diagnostics_.embark_rejected;
            return core::Error::make(core::ErrorCode::InvalidState, "La unidad no es compatible con embarque");
        }
        bool found = false;
        for (const UnitGroup& g : land->units) {
            if (g.type == type && g.quantity >= quantity) {
                found = true;
                break;
            }
        }
        if (!found) {
            ++diagnostics_.embark_rejected;
            return core::Error::make(core::ErrorCode::InvalidArgument, "Cantidad superior a la disponible en tierra");
        }
        req_weight = quantity * w;
    }

    if (req_weight <= 0 || req_weight > free_cap) {
        ++diagnostics_.embark_rejected;
        set_status_message("Capacidad insuficiente (%d/%d libre).", free_cap, total_cap);
        return core::Error::make(core::ErrorCode::InvalidState,
                                 "Capacidad de transporte insuficiente para embarcar");
    }

    cancel_move_order(land->id);
    AmphibiousOperation op = {};
    op.op_id = next_amph_op_id_++;
    op.is_disembark = false;
    op.transport_army_id = fleet->id;
    op.land_army_id = land->id;
    op.province_id = pid;
    op.unit_type = type;
    op.requested_quantity = quantity;
    op.hostile_landing = false;
    op.state = AmphibiousState::PreparingEmbark;
    op.start_time = sim_->current_time();
    op.token = static_cast<std::int64_t>(op.op_id);

    land->amphibious_state = AmphibiousState::PreparingEmbark;
    land->linked_transport_id = fleet->id;

    if (out_op_id != nullptr) {
        *out_op_id = op.op_id;
    }

    std::int64_t embark_dur = config_.embark_time_seconds;
    if (embark_dur > 0 && pid < infra_.size() && infra_[pid].has_harbor) {
        embark_dur = std::max<std::int64_t>(60, (embark_dur * config_.harbor_amphibious_time_pct) / 100);
    }

    if (embark_dur <= 0) {
        op.eta_time = op.start_time;
        execute_embark_transfer(op, op.start_time);
        return core::Error::ok();
    }

    op.eta_time = op.start_time + embark_dur;
    op.event_id = sim_->schedule_in(
        embark_dur,
        kMilitaryEmbarkCompleteEvent,
        kMilitarySubsystemId,
        22,
        static_cast<std::uint64_t>(op.op_id),
        op.token,
        "Embarque anfibio completado");
    amphibious_ops_.push_back(op);
    set_status_message("Preparando embarque de %s en %s.", land->name.c_str(), fleet->name.c_str());
    return core::Error::ok();
}

void MilitarySystem::execute_embark_transfer(
    const AmphibiousOperation& op,
    simulation::WorldTime /*now*/) noexcept {
    Army* land = find_army_mut(op.land_army_id);
    Army* fleet = find_army_mut(op.transport_army_id);
    if (land == nullptr || !land->is_alive() || fleet == nullptr || !fleet->is_alive() ||
        land->location_province != op.province_id || fleet->location_province != op.province_id ||
        land->active_battle_id != kInvalidMilitaryId || fleet->active_battle_id != kInvalidMilitaryId) {
        if (land != nullptr && land->amphibious_state == AmphibiousState::PreparingEmbark) {
            land->amphibious_state = AmphibiousState::Interrupted;
            land->linked_transport_id = kInvalidMilitaryId;
        }
        ++diagnostics_.amphibious_interrupted;
        set_status_message("Embarque interrumpido por cambio de situación.");
        return;
    }

    std::int32_t req_weight = 0;
    std::vector<UnitGroup> moved_groups;
    if (op.requested_quantity == 0) {
        for (const UnitGroup& g : land->units) {
            if (g.quantity <= 0 || g.hp_total <= 0) continue;
            req_weight += g.quantity * unit_def(config_, g.type).cargo_weight;
        }
        if (req_weight > (fleet->transport_capacity_total(config_) - fleet->cargo_used(config_))) {
            land->amphibious_state = AmphibiousState::Interrupted;
            land->linked_transport_id = kInvalidMilitaryId;
            ++diagnostics_.amphibious_interrupted;
            set_status_message("Embarque interrumpido: capacidad insuficiente.");
            return;
        }
        moved_groups = land->units;
        land->units.clear();
    } else {
        std::size_t idx = land->units.size();
        for (std::size_t i = 0; i < land->units.size(); ++i) {
            if (land->units[i].type == op.unit_type && land->units[i].quantity >= op.requested_quantity) {
                idx = i;
                break;
            }
        }
        if (idx >= land->units.size()) {
            land->amphibious_state = AmphibiousState::Interrupted;
            land->linked_transport_id = kInvalidMilitaryId;
            ++diagnostics_.amphibious_interrupted;
            return;
        }
        req_weight = op.requested_quantity * unit_def(config_, op.unit_type).cargo_weight;
        if (req_weight > (fleet->transport_capacity_total(config_) - fleet->cargo_used(config_))) {
            land->amphibious_state = AmphibiousState::Interrupted;
            land->linked_transport_id = kInvalidMilitaryId;
            ++diagnostics_.amphibious_interrupted;
            return;
        }
        UnitGroup& sg = land->units[idx];
        const std::int32_t orig_qty = sg.quantity;
        const std::int32_t orig_hp = sg.hp_total;
        const std::int32_t moved_hp = (op.requested_quantity == orig_qty)
                                          ? orig_hp
                                          : std::max<std::int32_t>(1, (orig_hp * op.requested_quantity) / orig_qty);
        UnitGroup mg = {};
        mg.unit_id = (op.requested_quantity == orig_qty) ? sg.unit_id : next_unit_id_++;
        mg.owner_nation = sg.owner_nation;
        mg.type = sg.type;
        mg.quantity = op.requested_quantity;
        mg.hp_total = moved_hp;
        mg.experience = sg.experience;
        mg.state = OperationalState::Active;
        moved_groups.push_back(mg);

        sg.quantity -= op.requested_quantity;
        sg.hp_total = std::max<std::int32_t>(0, orig_hp - moved_hp);
        cleanup_destroyed_units(*land);
    }

    // Integrar en la carga del transporte evitando duplicación por army_id.
    EmbarkedForce* target_ef = nullptr;
    for (EmbarkedForce& ef : fleet->embarked_forces) {
        if (ef.army_id == land->id) {
            target_ef = &ef;
            break;
        }
    }
    if (target_ef == nullptr) {
        EmbarkedForce ef = {};
        ef.army_id = land->id;
        ef.name = land->name;
        ef.owner_nation = land->owner_nation;
        ef.morale = land->morale;
        ef.organization = land->organization;
        ef.experience = land->experience;
        ef.supply_pct = land->supply_pct;
        ef.amphibious_state = AmphibiousState::Embarked;
        ef.units = std::move(moved_groups);
        fleet->embarked_forces.push_back(std::move(ef));
    } else {
        const std::int32_t dq = target_ef->total_quantity();
        std::int32_t sq = 0;
        for (const UnitGroup& mg : moved_groups) sq += mg.quantity;
        const std::int32_t tq = std::max<std::int32_t>(1, dq + sq);
        target_ef->morale = (target_ef->morale * dq + land->morale * sq) / tq;
        target_ef->organization = (target_ef->organization * dq + land->organization * sq) / tq;
        target_ef->experience = (target_ef->experience * dq + land->experience * sq) / tq;
        target_ef->supply_pct = (target_ef->supply_pct * dq + land->supply_pct * sq) / tq;
        target_ef->amphibious_state = AmphibiousState::Embarked;
        for (const UnitGroup& mg : moved_groups) {
            bool merged = false;
            for (UnitGroup& dg : target_ef->units) {
                if (dg.type == mg.type) {
                    const std::int32_t gsum = std::max<std::int32_t>(1, dg.quantity + mg.quantity);
                    dg.experience = (dg.experience * dg.quantity + mg.experience * mg.quantity) / gsum;
                    dg.quantity += mg.quantity;
                    dg.hp_total += mg.hp_total;
                    merged = true;
                    break;
                }
            }
            if (!merged) target_ef->units.push_back(mg);
        }
    }

    if (land->units.empty()) {
        land->state = OperationalState::Destroyed; // Retirada de tierra; existe exclusivamente embarcada
        land->amphibious_state = AmphibiousState::Embarked;
        land->linked_transport_id = fleet->id;
    } else {
        land->amphibious_state = AmphibiousState::None;
        land->linked_transport_id = kInvalidMilitaryId;
    }

    ++diagnostics_.embark_completed;
    sync_all_nation_upkeep();
    set_status_message("Tropas embarcadas en %s (%d/%d cap.).",
                       fleet->name.c_str(),
                       fleet->cargo_used(config_),
                       fleet->transport_capacity_total(config_));
}

core::Error MilitarySystem::order_disembark(
    std::uint32_t transport_army_id,
    std::uint16_t target_province,
    std::uint32_t embarked_army_id,
    UnitType type,
    std::int32_t quantity,
    std::uint32_t* out_op_id) noexcept {
    if (world_ == nullptr || sim_ == nullptr) {
        return core::Error::make(core::ErrorCode::NotInitialized, "Sistema militar no inicializado");
    }
    Army* fleet = find_army_mut(transport_army_id);
    if (fleet == nullptr || !fleet->is_alive() || fleet->domain != UnitDomain::Naval) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Flota no válida para desembarco");
    }
    if (!fleet->is_carrying_troops()) {
        return core::Error::make(core::ErrorCode::InvalidState, "La flota no transporta tropas embarcadas");
    }
    if (fleet->active_battle_id != kInvalidMilitaryId) {
        return core::Error::make(core::ErrorCode::InvalidState, "No se puede iniciar desembarco en combate");
    }
    if (fleet->amphibious_state == AmphibiousState::Landing ||
        fleet->amphibious_state == AmphibiousState::PreparingLanding) {
        return core::Error::make(core::ErrorCode::InvalidState, "Ya hay un desembarco en curso");
    }

    const std::uint16_t dest_pid = (target_province == world::kNoProvince)
                                       ? fleet->location_province
                                       : target_province;
    if (dest_pid >= world_->provinces.size() || !world_->provinces[dest_pid].is_coastal) {
        return core::Error::make(core::ErrorCode::InvalidState, "El desembarco requiere un puerto o costa válida");
    }
    if (!valid_docked_port(naval_graph_, *fleet, dest_pid) || dest_pid != fleet->location_province) {
        return core::Error::make(core::ErrorCode::InvalidState, "La flota debe atracar primero en el puerto destino");
    }

    EmbarkedForce* ef = nullptr;
    for (EmbarkedForce& cand : fleet->embarked_forces) {
        if (cand.total_quantity() <= 0) continue;
        if (embarked_army_id == kInvalidMilitaryId || cand.army_id == embarked_army_id) {
            ef = &cand;
            break;
        }
    }
    if (ef == nullptr) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Fuerza embarcada no encontrada en la flota");
    }

    if (quantity < 0) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Cantidad de desembarco inválida");
    }
    if (quantity > 0) {
        bool ok_qty = false;
        for (const UnitGroup& g : ef->units) {
            if (g.type == type && g.quantity >= quantity) {
                ok_qty = true;
                break;
            }
        }
        if (!ok_qty) {
            return core::Error::make(core::ErrorCode::InvalidArgument, "Cantidad superior a las tropas embarcadas");
        }
    }

    cancel_move_order(fleet->id);
    const bool hostile = !can_nation_transit(fleet->owner_nation, world_->provinces[dest_pid].nation_id) ||
                         are_nations_hostile(fleet->owner_nation, world_->provinces[dest_pid].nation_id);
    std::int64_t duration = config_.disembark_time_seconds;
    if (hostile && duration > 0) {
        duration = (duration * (100 + config_.hostile_landing_extra_time_pct)) / 100;
    }
    if (duration > 0 && dest_pid < infra_.size() && infra_[dest_pid].has_harbor) {
        duration = std::max<std::int64_t>(60, (duration * config_.harbor_amphibious_time_pct) / 100);
    }

    AmphibiousOperation op = {};
    op.op_id = next_amph_op_id_++;
    op.is_disembark = true;
    op.transport_army_id = fleet->id;
    op.land_army_id = ef->army_id;
    op.province_id = dest_pid;
    op.unit_type = type;
    op.requested_quantity = quantity;
    op.hostile_landing = hostile;
    op.state = AmphibiousState::Landing;
    op.start_time = sim_->current_time();
    op.token = static_cast<std::int64_t>(op.op_id);

    fleet->amphibious_state = AmphibiousState::Landing;
    ef->amphibious_state = AmphibiousState::Landing;

    if (out_op_id != nullptr) {
        *out_op_id = op.op_id;
    }

    if (duration <= 0) {
        op.eta_time = op.start_time;
        execute_disembark_transfer(op, op.start_time);
        return core::Error::ok();
    }

    op.eta_time = op.start_time + duration;
    op.event_id = sim_->schedule_in(
        duration,
        kMilitaryDisembarkCompleteEvent,
        kMilitarySubsystemId,
        22,
        static_cast<std::uint64_t>(op.op_id),
        op.token,
        hostile ? "Desembarco anfibio hostil" : "Desembarco anfibio");
    amphibious_ops_.push_back(op);
    set_status_message("%s en %s (ETA ~%.1f h).",
                       hostile ? "Asalto anfibio" : "Desembarco",
                       world_->provinces[dest_pid].name.c_str(),
                       static_cast<double>(duration) / 3600.0);
    return core::Error::ok();
}

void MilitarySystem::execute_disembark_transfer(
    const AmphibiousOperation& op,
    simulation::WorldTime now) noexcept {
    Army* fleet = find_army_mut(op.transport_army_id);
    if (fleet == nullptr || !fleet->is_alive() ||
        fleet->location_province != op.province_id ||
        !world_->provinces[op.province_id].is_coastal ||
        fleet->active_battle_id != kInvalidMilitaryId) {
        if (fleet != nullptr) {
            fleet->amphibious_state = AmphibiousState::Interrupted;
            for (EmbarkedForce& ef : fleet->embarked_forces) {
                if (ef.army_id == op.land_army_id) {
                    ef.amphibious_state = AmphibiousState::Embarked;
                }
            }
        }
        ++diagnostics_.amphibious_interrupted;
        set_status_message("Desembarco interrumpido: la flota no pudo completar la operación.");
        return;
    }

    std::size_t ef_idx = fleet->embarked_forces.size();
    for (std::size_t i = 0; i < fleet->embarked_forces.size(); ++i) {
        if (fleet->embarked_forces[i].army_id == op.land_army_id) {
            ef_idx = i;
            break;
        }
    }
    if (ef_idx >= fleet->embarked_forces.size()) {
        fleet->amphibious_state = AmphibiousState::None;
        ++diagnostics_.amphibious_interrupted;
        return;
    }

    EmbarkedForce& ef = fleet->embarked_forces[ef_idx];
    const std::string saved_name = ef.name;
    const std::uint8_t saved_owner = ef.owner_nation;
    const std::int32_t saved_morale = ef.morale;
    const std::int32_t saved_org = ef.organization;
    const std::int32_t saved_exp = ef.experience;
    const std::int32_t saved_supply = ef.supply_pct;
    const std::uint32_t saved_army_id = ef.army_id;

    std::vector<UnitGroup> landed_groups;
    bool full_unload = false;

    if (op.requested_quantity == 0) {
        landed_groups = std::move(ef.units);
        ef.units.clear();
        full_unload = true;
    } else {
        std::size_t g_idx = ef.units.size();
        for (std::size_t i = 0; i < ef.units.size(); ++i) {
            if (ef.units[i].type == op.unit_type && ef.units[i].quantity >= op.requested_quantity) {
                g_idx = i;
                break;
            }
        }
        if (g_idx >= ef.units.size()) {
            fleet->amphibious_state = AmphibiousState::None;
            ef.amphibious_state = AmphibiousState::Embarked;
            ++diagnostics_.amphibious_interrupted;
            return;
        }
        UnitGroup& sg = ef.units[g_idx];
        const std::int32_t orig_qty = sg.quantity;
        const std::int32_t orig_hp = sg.hp_total;
        const std::int32_t moved_hp = (op.requested_quantity == orig_qty)
                                          ? orig_hp
                                          : std::max<std::int32_t>(1, (orig_hp * op.requested_quantity) / orig_qty);
        UnitGroup lg = {};
        lg.unit_id = (op.requested_quantity == orig_qty) ? sg.unit_id : next_unit_id_++;
        lg.owner_nation = sg.owner_nation;
        lg.type = sg.type;
        lg.quantity = op.requested_quantity;
        lg.hp_total = moved_hp;
        lg.experience = sg.experience;
        lg.state = OperationalState::Active;
        landed_groups.push_back(lg);

        sg.quantity -= op.requested_quantity;
        sg.hp_total = std::max<std::int32_t>(0, orig_hp - moved_hp);
        ef.units.erase(
            std::remove_if(ef.units.begin(), ef.units.end(),
                           [](const UnitGroup& g) { return g.quantity <= 0 || g.hp_total <= 0; }),
            ef.units.end());
        if (ef.units.empty()) {
            full_unload = true;
        }
    }

    if (full_unload) {
        fleet->embarked_forces.erase(fleet->embarked_forces.begin() + static_cast<std::ptrdiff_t>(ef_idx));
    } else {
        ef.amphibious_state = AmphibiousState::Embarked;
    }
    fleet->amphibious_state = AmphibiousState::None;

    // Restaurar el ejército terrestre conservando su ID estable si está libre.
    std::uint32_t landed_id = kInvalidMilitaryId;
    Army* orig_land = find_army_mut(saved_army_id);
    if (orig_land != nullptr && orig_land->units.empty() &&
        orig_land->amphibious_state == AmphibiousState::Embarked) {
        orig_land->owner_nation = saved_owner;
        orig_land->location_province = op.province_id;
        orig_land->origin_province = op.province_id;
        orig_land->destination_province = world::kNoProvince;
        orig_land->route.clear();
        orig_land->route_index = 0;
        orig_land->morale = saved_morale;
        orig_land->organization = saved_org;
        orig_land->experience = saved_exp;
        orig_land->supply_pct = saved_supply;
        orig_land->isolated = is_province_isolated(op.province_id, saved_owner);
        orig_land->state = OperationalState::Active;
        orig_land->amphibious_state = AmphibiousState::Completed;
        orig_land->linked_transport_id = kInvalidMilitaryId;
        orig_land->units = std::move(landed_groups);
        landed_id = orig_land->id;
    } else {
        create_empty_army(saved_owner, op.province_id, UnitDomain::Land,
                          full_unload ? saved_name.c_str() : nullptr, landed_id);
        Army* nl = find_army_mut(landed_id);
        if (nl != nullptr) {
            nl->morale = saved_morale;
            nl->organization = saved_org;
            nl->experience = saved_exp;
            nl->supply_pct = saved_supply;
            nl->amphibious_state = AmphibiousState::Completed;
            nl->units = std::move(landed_groups);
        }
    }

    ++diagnostics_.disembark_completed;
    sync_all_nation_upkeep();

    // Resolver llegada a tierra: combate anfibio si hay defensor enemigo u ocupación si está libre.
    Army* landed = find_army_mut(landed_id);
    if (landed != nullptr && landed->is_alive()) {
        trigger_neutral_trespass_if_needed(landed->owner_nation, op.province_id);
        std::uint32_t enemy_land_id = kInvalidMilitaryId;
        for (const Army& cand : armies_) {
            if (cand.is_alive() && cand.id != landed->id &&
                cand.location_province == op.province_id &&
                are_nations_hostile(landed->owner_nation, cand.owner_nation) &&
                cand.domain == UnitDomain::Land &&
                cand.active_battle_id == kInvalidMilitaryId) {
                enemy_land_id = cand.id;
                break;
            }
        }
        if (enemy_land_id != kInvalidMilitaryId) {
            start_battle(landed->id, enemy_land_id, op.province_id, now, /*is_amphibious_assault=*/true);
        } else if (are_nations_hostile(landed->owner_nation, world_->provinces[op.province_id].nation_id)) {
            occupy_province(op.province_id, landed->owner_nation, landed->id, kInvalidMilitaryId, now);
            landed->isolated = is_province_isolated(op.province_id, landed->owner_nation);
        } else {
            set_status_message("Desembarco completado en %s.",
                               world_->provinces[op.province_id].name.c_str());
        }
    }
}

void MilitarySystem::handle_embark_complete(
    const simulation::SimulationEvent& ev,
    simulation::WorldTime now) {
    const std::uint32_t op_id = static_cast<std::uint32_t>(ev.payload_a);
    const std::int64_t tok = ev.payload_b;
    for (std::size_t i = 0; i < amphibious_ops_.size(); ++i) {
        if (amphibious_ops_[i].op_id == op_id && amphibious_ops_[i].token == tok &&
            !amphibious_ops_[i].is_disembark) {
            const AmphibiousOperation op = amphibious_ops_[i];
            amphibious_ops_.erase(amphibious_ops_.begin() + static_cast<std::ptrdiff_t>(i));
            execute_embark_transfer(op, now);
            return;
        }
    }
}

void MilitarySystem::handle_disembark_complete(
    const simulation::SimulationEvent& ev,
    simulation::WorldTime now) {
    const std::uint32_t op_id = static_cast<std::uint32_t>(ev.payload_a);
    const std::int64_t tok = ev.payload_b;
    for (std::size_t i = 0; i < amphibious_ops_.size(); ++i) {
        if (amphibious_ops_[i].op_id == op_id && amphibious_ops_[i].token == tok &&
            amphibious_ops_[i].is_disembark) {
            const AmphibiousOperation op = amphibious_ops_[i];
            amphibious_ops_.erase(amphibious_ops_.begin() + static_cast<std::ptrdiff_t>(i));
            execute_disembark_transfer(op, now);
            return;
        }
    }
}

bool MilitarySystem::cancel_amphibious_operation(std::uint32_t army_id) noexcept {
    bool cancelled = false;
    for (std::size_t i = amphibious_ops_.size(); i > 0; --i) {
        const std::size_t idx = i - 1U;
        if (amphibious_ops_[idx].land_army_id == army_id ||
            amphibious_ops_[idx].transport_army_id == army_id) {
            const AmphibiousOperation op = amphibious_ops_[idx];
            if (op.event_id != simulation::kInvalidEventId && sim_ != nullptr) {
                sim_->cancel_event(op.event_id);
            }
            if (!op.is_disembark) {
                Army* land = find_army_mut(op.land_army_id);
                if (land != nullptr && land->amphibious_state == AmphibiousState::PreparingEmbark) {
                    land->amphibious_state = AmphibiousState::Interrupted;
                    land->linked_transport_id = kInvalidMilitaryId;
                }
            } else {
                Army* fleet = find_army_mut(op.transport_army_id);
                if (fleet != nullptr) {
                    fleet->amphibious_state = AmphibiousState::Interrupted;
                    for (EmbarkedForce& ef : fleet->embarked_forces) {
                        if (ef.army_id == op.land_army_id) {
                            ef.amphibious_state = AmphibiousState::Embarked;
                        }
                    }
                }
            }
            amphibious_ops_.erase(amphibious_ops_.begin() + static_cast<std::ptrdiff_t>(idx));
            ++diagnostics_.amphibious_interrupted;
            cancelled = true;
        }
    }
    if (cancelled) {
        set_status_message("Operación anfibia cancelada; las unidades siguen disponibles.");
    }
    return cancelled;
}

void MilitarySystem::cancel_ops_for_fleet(std::uint32_t fleet_id) noexcept {
    cancel_amphibious_operation(fleet_id);
}

void MilitarySystem::apply_damage_to_embarked_cargo(Army& fleet, std::int32_t hull_damage) noexcept {
    if (hull_damage <= 0 || fleet.embarked_forces.empty() || config_.embark_damage_spill_pct <= 0) {
        return;
    }
    const std::int32_t spill = (hull_damage * config_.embark_damage_spill_pct) / 100;
    if (spill <= 0) {
        return;
    }
    std::int32_t total_cargo_hp = 0;
    for (const EmbarkedForce& ef : fleet.embarked_forces) total_cargo_hp += ef.total_hp();
    if (total_cargo_hp <= 0) return;

    for (EmbarkedForce& ef : fleet.embarked_forces) {
        std::int32_t ef_dmg = std::max<std::int32_t>(
            1, static_cast<std::int32_t>((static_cast<std::int64_t>(spill) * ef.total_hp()) / total_cargo_hp));
        for (UnitGroup& g : ef.units) {
            if (ef_dmg <= 0 || g.quantity <= 0 || g.hp_total <= 0) continue;
            const std::int32_t applied = std::min(g.hp_total, ef_dmg);
            g.hp_total -= applied;
            ef_dmg -= applied;
            const std::int32_t max_hp = std::max<std::int32_t>(1, unit_def(config_, g.type).max_hp);
            const std::int32_t alive_qty = (g.hp_total <= 0) ? 0 : (g.hp_total + max_hp - 1) / max_hp;
            const std::int32_t lost = std::max<std::int32_t>(0, g.quantity - alive_qty);
            if (lost > 0) {
                g.quantity = alive_qty;
                diagnostics_.total_units_destroyed += static_cast<std::uint64_t>(lost);
                diagnostics_.embarked_losses_from_sinking += static_cast<std::uint64_t>(lost);
            }
        }
        ef.units.erase(
            std::remove_if(ef.units.begin(), ef.units.end(),
                           [](const UnitGroup& g) { return g.quantity <= 0 || g.hp_total <= 0; }),
            ef.units.end());
        ef.morale = clamp_i32(ef.morale - 3, 0, 100);
    }
    fleet.embarked_forces.erase(
        std::remove_if(fleet.embarked_forces.begin(), fleet.embarked_forces.end(),
                       [](const EmbarkedForce& ef) { return ef.units.empty(); }),
        fleet.embarked_forces.end());
}

std::int32_t MilitarySystem::apply_sinking_casualties(
    Army& fleet,
    std::int32_t loss_pct,
    std::uint16_t survivor_pid) noexcept {
    if (fleet.embarked_forces.empty()) {
        return 0;
    }
    const std::int32_t clamped_loss_pct = clamp_i32(loss_pct, 0, 100);
    const bool valid_coast = (world_ != nullptr && survivor_pid < world_->provinces.size() &&
                              world_->provinces[survivor_pid].is_coastal);
    std::int32_t total_lost = 0;

    for (EmbarkedForce& ef : fleet.embarked_forces) {
        std::vector<UnitGroup> survivors;
        for (UnitGroup& g : ef.units) {
            if (g.quantity <= 0 || g.hp_total <= 0) continue;
            std::int32_t lost = (g.quantity * clamped_loss_pct + 50) / 100;
            lost = clamp_i32(lost, 0, g.quantity);
            const std::int32_t surv = g.quantity - lost;
            if (valid_coast && surv > 0) {
                UnitGroup sg = g;
                sg.quantity = surv;
                sg.hp_total = std::max<std::int32_t>(1, (g.hp_total * surv) / g.quantity);
                survivors.push_back(sg);
                total_lost += lost;
                diagnostics_.total_units_destroyed += static_cast<std::uint64_t>(lost);
                diagnostics_.embarked_losses_from_sinking += static_cast<std::uint64_t>(lost);
            } else {
                total_lost += g.quantity;
                diagnostics_.total_units_destroyed += static_cast<std::uint64_t>(g.quantity);
                diagnostics_.embarked_losses_from_sinking += static_cast<std::uint64_t>(g.quantity);
            }
        }
        if (!survivors.empty()) {
            std::uint32_t sid = kInvalidMilitaryId;
            create_empty_army(ef.owner_nation, survivor_pid, UnitDomain::Land, ef.name.c_str(), sid);
            Army* sa = find_army_mut(sid);
            if (sa != nullptr) {
                sa->morale = clamp_i32(ef.morale - config_.sinking_morale_penalty, 10, 100);
                sa->organization = clamp_i32(ef.organization - 25, 10, 100);
                sa->experience = ef.experience;
                sa->supply_pct = ef.supply_pct;
                sa->amphibious_state = AmphibiousState::Interrupted;
                sa->units = std::move(survivors);
            }
        }
    }

    fleet.embarked_forces.clear();
    sync_all_nation_upkeep();
    return total_lost;
}

std::vector<MilitaryTransportSnapshot> MilitarySystem::capture_transport_snapshots() const {
    std::vector<MilitaryTransportSnapshot> out;
    for (const Army& a : armies_) {
        if (a.domain == UnitDomain::Naval && a.is_alive() &&
            (!a.embarked_forces.empty() || a.amphibious_state != AmphibiousState::None)) {
            MilitaryTransportSnapshot snap = {};
            snap.fleet_army_id = a.id;
            snap.embarked_forces = a.embarked_forces;
            snap.fleet_state = a.amphibious_state;
            out.push_back(std::move(snap));
        }
    }
    return out;
}

bool MilitarySystem::restore_transport_snapshots(
    const std::vector<MilitaryTransportSnapshot>& snapshots) noexcept {
    bool all_ok = true;
    for (const MilitaryTransportSnapshot& snap : snapshots) {
        Army* fleet = find_army_mut(snap.fleet_army_id);
        if (fleet == nullptr || !fleet->is_alive() || fleet->domain != UnitDomain::Naval) {
            all_ok = false;
            continue;
        }
        std::int32_t needed = 0;
        for (const EmbarkedForce& ef : snap.embarked_forces) {
            needed += ef.cargo_weight_used(config_);
        }
        if (needed > fleet->transport_capacity_total(config_)) {
            all_ok = false;
            continue;
        }
        fleet->embarked_forces = snap.embarked_forces;
        fleet->amphibious_state = snap.fleet_state;
    }
    sync_all_nation_upkeep();
    diagnostics_.military_checksum = compute_checksum();
    return all_ok;
}

std::uint64_t MilitarySystem::compute_checksum() const noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    h = fnv1a_mix(h, naval_graph_.compute_checksum());
    h = fnv1a_mix(h, armies_.size());
    for (const Army& a : armies_) {
        h = fnv1a_mix(h, a.id);
        h = fnv1a_mix(h, a.owner_nation);
        h = fnv1a_mix(h, a.location_province);
        if (a.domain == UnitDomain::Naval) {
            h = fnv1a_mix(h, a.naval_node_id);
            h = fnv1a_mix(h, static_cast<std::uint64_t>(static_cast<std::int64_t>(std::lround(a.nav_x * 10.0f))));
            h = fnv1a_mix(h, static_cast<std::uint64_t>(static_cast<std::int64_t>(std::lround(a.nav_y * 10.0f))));
        }
        h = fnv1a_mix(h, static_cast<std::uint64_t>(a.state));
        h = fnv1a_mix(h, static_cast<std::uint64_t>(a.forced_march ? 1U : 0U));
        h = fnv1a_mix(h, static_cast<std::uint64_t>(a.amphibious_state));
        h = fnv1a_mix(h, static_cast<std::uint64_t>(a.morale));
        h = fnv1a_mix(h, static_cast<std::uint64_t>(a.organization));
        h = fnv1a_mix(h, static_cast<std::uint64_t>(a.experience));
        h = fnv1a_mix(h, static_cast<std::uint64_t>(a.total_losses));
        h = fnv1a_mix(h, a.units.size());
        for (const UnitGroup& g : a.units) {
            h = fnv1a_mix(h, static_cast<std::uint64_t>(g.type));
            h = fnv1a_mix(h, static_cast<std::uint64_t>(g.quantity));
            h = fnv1a_mix(h, static_cast<std::uint64_t>(g.hp_total));
            h = fnv1a_mix(h, static_cast<std::uint64_t>(g.experience));
        }
        h = fnv1a_mix(h, a.embarked_forces.size());
        for (const EmbarkedForce& ef : a.embarked_forces) {
            h = fnv1a_mix(h, ef.army_id);
            h = fnv1a_mix(h, ef.owner_nation);
            h = fnv1a_mix(h, static_cast<std::uint64_t>(ef.morale));
            h = fnv1a_mix(h, static_cast<std::uint64_t>(ef.organization));
            h = fnv1a_mix(h, static_cast<std::uint64_t>(ef.experience));
            h = fnv1a_mix(h, static_cast<std::uint64_t>(ef.amphibious_state));
            for (const UnitGroup& g : ef.units) {
                h = fnv1a_mix(h, static_cast<std::uint64_t>(g.type));
                h = fnv1a_mix(h, static_cast<std::uint64_t>(g.quantity));
                h = fnv1a_mix(h, static_cast<std::uint64_t>(g.hp_total));
                h = fnv1a_mix(h, static_cast<std::uint64_t>(g.experience));
            }
        }
    }
    for (const ProvinceInfrastructure& pi : infra_) {
        h = fnv1a_mix(h, (pi.has_railroad ? 1ULL : 0ULL) | (pi.has_harbor ? 2ULL : 0ULL) |
                         (pi.railroad_building ? 4ULL : 0ULL) | (pi.harbor_building ? 8ULL : 0ULL));
    }
    h = fnv1a_mix(h, diagnostics_.occupations_completed);
    h = fnv1a_mix(h, diagnostics_.battles_finished);
    h = fnv1a_mix(h, diagnostics_.total_units_destroyed);
    h = fnv1a_mix(h, diagnostics_.embark_completed);
    h = fnv1a_mix(h, diagnostics_.disembark_completed);
    h = fnv1a_mix(h, diagnostics_.embarked_losses_from_sinking);
    h = fnv1a_mix(h, diagnostics_.forced_marches_activated);
    h = fnv1a_mix(h, diagnostics_.railroads_built);
    h = fnv1a_mix(h, diagnostics_.harbors_built);
    h = fnv1a_mix(h, diagnostics_.neutral_trespass_wars);
    return h;
}

} // namespace engine::military
