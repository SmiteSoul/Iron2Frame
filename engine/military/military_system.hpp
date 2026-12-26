#ifndef ENGINE_MILITARY_MILITARY_SYSTEM_HPP
#define ENGINE_MILITARY_MILITARY_SYSTEM_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "engine/core/error.hpp"
#include "engine/economy/economy_system.hpp"
#include "engine/geo/geo_projector.hpp"
#include "engine/geo/geo_types.hpp"
#include "engine/military/military_data.hpp"
#include "engine/military/military_types.hpp"
#include "engine/military/naval_graph.hpp"
#include "engine/simulation/simulation_manager.hpp"
#include "engine/world/world_types.hpp"

namespace engine::military {

/// Sistema militar determinista y monohilo controlado exclusivamente por eventos
/// discretos de `SimulationManager`. Gestiona unidades, ejércitos, movimiento por
/// grafo, combate terrestre/naval/aéreo/a distancia, moral, ocupación y mantenimiento.
class MilitarySystem final : public simulation::ISimulationSubsystem {
public:
    MilitarySystem() = default;

    std::uint16_t subsystem_id() const noexcept override { return kMilitarySubsystemId; }
    const char* subsystem_name() const noexcept override { return "Sistema Militar"; }

    /// Inicializa el sistema militar acoplado al mundo, la simulación y la economía.
    /// Si `spawn_initial_garrisons` es true, despliega guarniciones iniciales modestas
    /// para inspección y prueba inmediata sin alterar las reservas económicas iniciales.
    core::Error initialize(
        world::WorldMap& world,
        simulation::SimulationManager& sim,
        economy::EconomySystem& econ,
        const MilitaryConfig& config = make_default_military_config(),
        const geo::RealScenarioPeriod* real_period = nullptr,
        const geo::RealMapContext* real_ctx = nullptr,
        bool spawn_initial_garrisons = true) noexcept;

    void reset() noexcept;

    /// Despachado exclusivamente por SimulationScheduler al dispararse un evento militar.
    void on_simulation_event(
        const simulation::SimulationEvent& event,
        const simulation::SimulationTick& tick) override;

    // --- Consultas de configuración y terreno ---
    const MilitaryConfig& config() const noexcept { return config_; }
    MilitaryConfig& mutable_config() noexcept { return config_; }
    const ProvinceTerrainInfo* province_terrain(std::uint16_t province_id) const noexcept;
    TerrainModifier terrain_modifier_for_province(std::uint16_t province_id) const noexcept;

    /// Comprueba si el mapa visual requiere volver a hornearse tras una ocupación.
    bool consume_map_dirty_flag() noexcept {
        const bool dirty = map_dirty_;
        map_dirty_ = false;
        return dirty;
    }

    // --- Economía y producción de unidades ---
    std::array<std::int64_t, economy::kResourceCount> calculate_unit_cost(
        UnitType type,
        std::int32_t quantity) const noexcept;

    bool can_afford_units(
        std::uint8_t nation_id,
        UnitType type,
        std::int32_t quantity) const noexcept;

    /// Ordena reclutar/fabricar unidades comprobando propiedad, costa (navales) y fondos.
    /// Nunca gasta recursos inexistentes. Programa evento de finalización.
    core::Error order_unit_production(
        std::uint8_t nation_id,
        std::uint16_t province_id,
        UnitType type,
        std::int32_t quantity,
        std::uint32_t* out_order_id = nullptr) noexcept;

    /// Crea unidades directamente (uso para pruebas automatizadas o guarnición inicial).
    core::Error spawn_units_direct(
        std::uint8_t nation_id,
        std::uint16_t province_id,
        UnitType type,
        std::int32_t quantity,
        std::uint32_t* out_army_id = nullptr,
        const char* custom_name = nullptr) noexcept;

    // --- Gestión de ejércitos ---
    core::Error create_empty_army(
        std::uint8_t nation_id,
        std::uint16_t province_id,
        UnitDomain domain,
        const char* name,
        std::uint32_t& out_army_id) noexcept;

    core::Error split_army(
        std::uint32_t source_army_id,
        UnitType type_to_split,
        std::int32_t quantity_to_split,
        std::uint32_t& out_new_army_id) noexcept;

    core::Error merge_armies(
        std::uint32_t target_army_id,
        std::uint32_t source_army_id) noexcept;

    bool destroy_army(std::uint32_t army_id) noexcept;

    ArmyStrengthBreakdown evaluate_army_strength(
        std::uint32_t army_id,
        bool is_attacking,
        std::uint16_t battle_province = world::kNoProvince) const noexcept;

    /// Consulta el coste de mantenimiento diario total de una nación.
    std::array<std::int64_t, economy::kResourceCount> nation_upkeep(
        std::uint8_t nation_id) const noexcept;

    // --- Movimiento y rutas por grafo ---
    core::Error find_route(
        std::uint32_t army_id,
        std::uint16_t destination_province,
        std::vector<std::uint16_t>& out_route,
        float& out_distance_px,
        std::int64_t& out_travel_seconds) const noexcept;

    core::Error issue_move_order(
        std::uint32_t army_id,
        std::uint16_t destination_province) noexcept;

    core::Error change_move_destination(
        std::uint32_t army_id,
        std::uint16_t new_destination_province) noexcept;

    bool cancel_move_order(std::uint32_t army_id) noexcept;

    /// Activa o desactiva la marcha forzada (+50 % velocidad con desgaste horario de salud/org).
    core::Error set_forced_march(std::uint32_t army_id, bool enabled) noexcept;

    /// Velocidad efectiva actual (px/h) considerando salud (<80 %), marcha forzada, territorio y ferrocarril.
    std::int32_t effective_army_speed_px_h(
        std::uint32_t army_id,
        std::uint16_t in_province = world::kNoProvince) const noexcept;

    /// Consulta el punto de cruce fronterizo y distancia de carretera entre dos provincias vecinas.
    bool land_hop_crossing_point(
        std::uint16_t from_pid,
        std::uint16_t to_pid,
        float& out_bx,
        float& out_by) const noexcept;
    float land_hop_distance_px(std::uint16_t from_pid, std::uint16_t to_pid) const noexcept;

    // --- Infraestructura provincial anti pay-to-win (ferrocarriles y puertos) ---
    const ProvinceInfrastructure* province_infrastructure(std::uint16_t province_id) const noexcept;
    bool nation_has_coal_for_rail(std::uint8_t nation_id) const noexcept;
    bool is_railroad_operational_for(std::uint16_t province_id, std::uint8_t army_nation) const noexcept;
    core::Error order_railroad_construction(std::uint8_t nation_id, std::uint16_t province_id) noexcept;
    core::Error order_harbor_construction(std::uint8_t nation_id, std::uint16_t province_id) noexcept;

    // --- Navegación exclusivamente marítima (grafo naval independiente) ---
    const NavalGraph& naval_graph() const noexcept { return naval_graph_; }

    core::Error find_naval_route_to_province(
        std::uint32_t army_id,
        std::uint16_t destination_province,
        std::vector<std::uint32_t>& out_nodes,
        float& out_distance_px,
        std::int64_t& out_travel_seconds) const noexcept;

    core::Error find_naval_route_to_point(
        std::uint32_t army_id,
        float world_x,
        float world_y,
        std::vector<std::uint32_t>& out_nodes,
        float& out_distance_px,
        std::int64_t& out_travel_seconds) const noexcept;

    core::Error issue_naval_move_to_node(
        std::uint32_t army_id,
        std::uint32_t goal_node_id) noexcept;

    core::Error issue_naval_move_to_point(
        std::uint32_t army_id,
        float world_x,
        float world_y) noexcept;

    /// Posición real (interpolada sobre el segmento activo de la simulación) en píxeles de mapa.
    /// Para unidades navales garantiza permanecer siempre sobre agua navegable o puerto.
    void army_world_position(
        const Army& army,
        simulation::WorldTime now,
        float& out_x,
        float& out_y) const noexcept;

    // --- Combate, bombardeo y retirada ---
    core::Error issue_ranged_attack(
        std::uint32_t attacker_army_id,
        std::uint16_t target_province,
        std::uint32_t* out_battle_id = nullptr) noexcept;

    core::Error order_retreat(
        std::uint32_t army_id,
        std::uint16_t retreat_province = world::kNoProvince) noexcept;

    // --- Transporte y desembarco anfibio ---
    /// Inicia el embarque completo (`quantity == 0`) o parcial (`quantity > 0`)
    /// de unidades terrestres desde una provincia costera hacia una flota con transportes.
    core::Error order_embark(
        std::uint32_t land_army_id,
        std::uint32_t transport_army_id,
        UnitType type = UnitType::Infantry,
        std::int32_t quantity = 0,
        std::uint32_t* out_op_id = nullptr) noexcept;

    /// Inicia el desembarco completo (`quantity == 0`) o parcial (`quantity > 0`)
    /// de tropas embarcadas en una provincia costera válida mediante evento discreto.
    core::Error order_disembark(
        std::uint32_t transport_army_id,
        std::uint16_t target_province = world::kNoProvince,
        std::uint32_t embarked_army_id = kInvalidMilitaryId,
        UnitType type = UnitType::Infantry,
        std::int32_t quantity = 0,
        std::uint32_t* out_op_id = nullptr) noexcept;

    /// Cancela o interrumpe de forma segura un embarque o desembarco activo sin perder tropas.
    bool cancel_amphibious_operation(std::uint32_t army_id) noexcept;

    /// Devuelve true si el identificador corresponde a un ejército actualmente embarcado.
    bool is_army_embarked(std::uint32_t army_id) const noexcept;

    /// Busca una flota compatible (misma nación, con capacidad libre) en la misma costa.
    std::uint32_t find_available_transport_in_province(
        std::uint8_t nation_id,
        std::uint16_t province_id) const noexcept;

    /// Captura/restaura las relaciones de carga embarcada para compatibilidad con guardados.
    std::vector<MilitaryTransportSnapshot> capture_transport_snapshots() const;
    bool restore_transport_snapshots(const std::vector<MilitaryTransportSnapshot>& snapshots) noexcept;

    // --- Consultas de estado ---
    const std::vector<Army>& armies() const noexcept { return armies_; }
    const Army* find_army(std::uint32_t army_id) const noexcept;
    Army* find_army_mut(std::uint32_t army_id) noexcept;
    std::vector<std::uint32_t> armies_in_province(std::uint16_t province_id) const noexcept;
    std::vector<std::uint32_t> armies_of_nation(std::uint8_t nation_id) const noexcept;
    const std::vector<ProductionOrder>& production_orders() const noexcept { return production_orders_; }
    const std::vector<ActiveBattle>& active_battles() const noexcept { return active_battles_; }
    const std::vector<AmphibiousOperation>& amphibious_operations() const noexcept { return amphibious_ops_; }
    const AmphibiousOperation* find_amphibious_op_for_army(std::uint32_t army_id) const noexcept;

    const BattleReport* recent_battle(std::size_t reverse_index) const noexcept;
    std::size_t battle_report_count() const noexcept { return battle_log_count_; }

    const TerritoryChangeRecord* recent_territory_change(std::size_t reverse_index) const noexcept;
    std::size_t territory_history_count() const noexcept { return territory_log_count_; }

    const MilitaryDiagnostics& diagnostics() const noexcept { return diagnostics_; }
    std::uint64_t compute_checksum() const noexcept;

    /// Comprueba si la provincia carece de provincias amigas adyacentes (aislamiento).
    bool is_province_isolated(std::uint16_t province_id, std::uint8_t nation_id) const noexcept;

    /// Recalcula el mantenimiento militar por nación y lo sincroniza con EconomySystem.
    void sync_all_nation_upkeep() noexcept;

    /// Mensaje breve legible del último suceso militar ocurrido (en español).
    const char* last_status_message() const noexcept { return last_message_; }

    /// Predicado opcional de hostilidad diplomática (si es nullptr, toda nación distinta es hostil).
    using HostilityPredicate = bool (*)(void* ctx, std::uint8_t nation_a, std::uint8_t nation_b) noexcept;
    void set_hostility_predicate(HostilityPredicate fn, void* ctx) noexcept {
        hostility_fn_ = fn;
        hostility_ctx_ = ctx;
    }
    bool are_nations_hostile(std::uint8_t nation_a, std::uint8_t nation_b) const noexcept {
        if (nation_a == nation_b) return false;
        if (hostility_fn_ != nullptr) {
            return hostility_fn_(hostility_ctx_, nation_a, nation_b);
        }
        return true;
    }

    /// Predicado opcional de tránsito diplomático (misma nación, aliado, derecho de paso o guerra).
    /// Si es nullptr, todas las provincias son transitables (modo militar autónomo).
    using TransitPredicate = bool (*)(void* ctx, std::uint8_t army_nation, std::uint8_t province_nation) noexcept;
    void set_transit_predicate(TransitPredicate fn, void* ctx) noexcept {
        transit_fn_ = fn;
        transit_ctx_ = ctx;
    }
    bool can_nation_transit(std::uint8_t army_nation, std::uint8_t province_nation) const noexcept {
        if (army_nation == province_nation || province_nation == world::kNoNation) return true;
        if (transit_fn_ != nullptr) {
            return transit_fn_(transit_ctx_, army_nation, province_nation);
        }
        return true;
    }

    /// Callback opcional al invadir una provincia neutral sin permiso de tránsito (guerra sorpresa).
    using NeutralTrespassCallback = void (*)(
        void* ctx,
        std::uint8_t aggressor,
        std::uint8_t victim,
        std::uint16_t province_id) noexcept;
    void set_neutral_trespass_callback(NeutralTrespassCallback fn, void* ctx) noexcept {
        trespass_fn_ = fn;
        trespass_ctx_ = ctx;
    }

private:
    std::int32_t territory_speed_modifier_pct(
        std::uint8_t army_nation,
        std::uint16_t province_id) const noexcept;

    std::int32_t army_hp_speed_modifier_pct(const Army& army) const noexcept;

    void compute_land_hop_segments(
        const Army& army,
        std::uint16_t from_pid,
        std::uint16_t to_pid,
        float& out_d1,
        float& out_d2,
        std::int64_t& out_sec1,
        std::int64_t& out_sec2) const noexcept;

    std::int64_t compute_hop_seconds(
        const Army& army,
        std::uint16_t from_pid,
        std::uint16_t to_pid,
        float& out_dist_px) const noexcept;

    bool can_step_between(
        UnitDomain domain,
        std::uint16_t from_pid,
        std::uint16_t to_pid,
        float& out_dist_px) const noexcept;

    void schedule_next_move_hop(Army& army, simulation::WorldTime now);
    void rescale_active_land_hop(Army& army, simulation::WorldTime now);
    void stop_forced_march_internal(Army& army) noexcept;
    void handle_production_complete(const simulation::SimulationEvent& ev, simulation::WorldTime now);
    void handle_move_arrive(const simulation::SimulationEvent& ev, simulation::WorldTime now);
    void handle_combat_tick(const simulation::SimulationEvent& ev, simulation::WorldTime now);
    void handle_upkeep_cycle(const simulation::SimulationEvent& ev, simulation::WorldTime now);
    void handle_embark_complete(const simulation::SimulationEvent& ev, simulation::WorldTime now);
    void handle_disembark_complete(const simulation::SimulationEvent& ev, simulation::WorldTime now);
    void handle_forced_march_tick(const simulation::SimulationEvent& ev, simulation::WorldTime now);
    void handle_infra_complete(const simulation::SimulationEvent& ev, simulation::WorldTime now);
    void trigger_neutral_trespass_if_needed(
        std::uint8_t invader_nation,
        std::uint16_t province_id) noexcept;
    void schedule_upkeep_cycle(simulation::WorldTime from_time);
    void execute_embark_transfer(const AmphibiousOperation& op, simulation::WorldTime now) noexcept;
    void execute_disembark_transfer(const AmphibiousOperation& op, simulation::WorldTime now) noexcept;
    std::int32_t apply_sinking_casualties(Army& fleet, std::int32_t loss_pct, std::uint16_t survivor_pid) noexcept;
    void apply_damage_to_embarked_cargo(Army& fleet, std::int32_t hull_damage) noexcept;
    void cancel_ops_for_fleet(std::uint32_t fleet_id) noexcept;

    void start_battle(
        std::uint32_t attacker_army_id,
        std::uint32_t defender_army_id,
        std::uint16_t province_id,
        simulation::WorldTime now,
        bool is_amphibious_assault = false);

    void apply_damage_to_army(
        Army& army,
        std::int32_t total_damage,
        std::array<std::int32_t, kUnitTypeCount>& out_losses) noexcept;

    void occupy_province(
        std::uint16_t province_id,
        std::uint8_t new_owner,
        std::uint32_t army_id,
        std::uint32_t battle_id,
        simulation::WorldTime now) noexcept;

    void record_battle_report(const BattleReport& report) noexcept;
    void record_territory_change(const TerritoryChangeRecord& rec) noexcept;
    void set_status_message(const char* fmt, ...) noexcept;
    std::uint16_t find_friendly_retreat_province(const Army& army) const noexcept;
    void cleanup_destroyed_units(Army& army) noexcept;

    MilitaryConfig config_ = {};
    world::WorldMap* world_ = nullptr;
    simulation::SimulationManager* sim_ = nullptr;
    economy::EconomySystem* econ_ = nullptr;

    std::vector<ProvinceTerrainInfo> terrain_profile_;
    std::vector<ProvinceInfrastructure> infra_;
    NavalGraph naval_graph_;
    std::vector<Army> armies_;
    std::vector<ProductionOrder> production_orders_;
    std::vector<ActiveBattle> active_battles_;
    std::vector<AmphibiousOperation> amphibious_ops_;

    std::array<BattleReport, kBattleLogCapacity> battle_log_ = {};
    std::size_t battle_log_head_ = 0;
    std::size_t battle_log_count_ = 0;

    std::array<TerritoryChangeRecord, kTerritoryHistoryCapacity> territory_log_ = {};
    std::size_t territory_log_head_ = 0;
    std::size_t territory_log_count_ = 0;

    std::uint32_t next_army_id_ = 1U;
    std::uint32_t next_unit_id_ = 1U;
    std::uint32_t next_order_id_ = 1U;
    std::uint32_t next_battle_id_ = 1U;
    std::uint32_t next_change_id_ = 1U;
    std::uint32_t next_amph_op_id_ = 1U;
    std::uint64_t next_upkeep_cycle_ = 1ULL;
    std::uint64_t last_upkeep_cycle_ = 0ULL;
    bool map_dirty_ = false;
    char last_message_[128] = {};
    MilitaryDiagnostics diagnostics_ = {};
    HostilityPredicate hostility_fn_ = nullptr;
    void* hostility_ctx_ = nullptr;
    TransitPredicate transit_fn_ = nullptr;
    void* transit_ctx_ = nullptr;
    NeutralTrespassCallback trespass_fn_ = nullptr;
    void* trespass_ctx_ = nullptr;
};

} // namespace engine::military

#endif // ENGINE_MILITARY_MILITARY_SYSTEM_HPP
