#ifndef ENGINE_MILITARY_MILITARY_TYPES_HPP
#define ENGINE_MILITARY_MILITARY_TYPES_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "engine/economy/economy_types.hpp"
#include "engine/military/naval_graph.hpp"
#include "engine/simulation/simulation_event.hpp"
#include "engine/simulation/world_clock.hpp"
#include "engine/world/world_types.hpp"

namespace engine::military {

/// Identificador único del subsistema militar dentro de SimulationScheduler.
constexpr std::uint16_t kMilitarySubsystemId = 300U;

/// Tipos de evento discretos del sistema militar (rango CustomStart + 10..19).
constexpr simulation::EventType kMilitaryProdCompleteEvent =
    static_cast<simulation::EventType>(static_cast<std::uint16_t>(simulation::EventType::CustomStart) + 10U);
constexpr simulation::EventType kMilitaryMoveArriveEvent =
    static_cast<simulation::EventType>(static_cast<std::uint16_t>(simulation::EventType::CustomStart) + 11U);
constexpr simulation::EventType kMilitaryCombatTickEvent =
    static_cast<simulation::EventType>(static_cast<std::uint16_t>(simulation::EventType::CustomStart) + 12U);
constexpr simulation::EventType kMilitaryUpkeepCycleEvent =
    static_cast<simulation::EventType>(static_cast<std::uint16_t>(simulation::EventType::CustomStart) + 13U);
constexpr simulation::EventType kMilitaryEmbarkCompleteEvent =
    static_cast<simulation::EventType>(static_cast<std::uint16_t>(simulation::EventType::CustomStart) + 14U);
constexpr simulation::EventType kMilitaryDisembarkCompleteEvent =
    static_cast<simulation::EventType>(static_cast<std::uint16_t>(simulation::EventType::CustomStart) + 15U);
constexpr simulation::EventType kMilitaryForcedMarchTickEvent =
    static_cast<simulation::EventType>(static_cast<std::uint16_t>(simulation::EventType::CustomStart) + 16U);
constexpr simulation::EventType kMilitaryInfraCompleteEvent =
    static_cast<simulation::EventType>(static_cast<std::uint16_t>(simulation::EventType::CustomStart) + 17U);

/// Tipo de infraestructura militar/logística provincial (anti pay-to-win).
enum class InfrastructureType : std::uint8_t {
    Railroad = 0, // Ferrocarril provincial (acelera tránsito si hay carbón)
    Harbor = 1    // Puerto costero (reduce a la mitad el tiempo de embarque/desembarco)
};

constexpr std::uint32_t kInvalidMilitaryId = 0U;
constexpr std::size_t kUnitTypeCount = 11U;
constexpr std::size_t kTerrainTypeCount = 7U;
constexpr std::size_t kBattleLogCapacity = 32U;
constexpr std::size_t kTerritoryHistoryCapacity = 48U;

/// Dominio operativo principal de una unidad o ejército.
enum class UnitDomain : std::uint8_t {
    Land = 0,  // Terrestre
    Naval = 1, // Naval
    Air = 2    // Aéreo
};

/// Catálogo inicial de las 11 categorías obligatorias de unidades.
enum class UnitType : std::uint8_t {
    // Terrestres (0..4)
    Infantry = 0,   // Infantería
    Cavalry = 1,    // Caballería
    Artillery = 2,  // Artillería
    ArmoredCar = 3, // Vehículos blindados
    Tank = 4,       // Tanques
    // Navales (5..8)
    Transport = 5,  // Transportes
    Submarine = 6,  // Submarinos
    Cruiser = 7,    // Cruceros
    Battleship = 8, // Acorazados
    // Aéreas (9..10)
    Fighter = 9,    // Cazas
    Bomber = 10     // Bombarderos
};

/// Estado operativo explícito de unidades y ejércitos.
enum class OperationalState : std::uint8_t {
    Active = 0,       // Activa / disponible
    InTransit = 1,    // En tránsito entre provincias
    InCombat = 2,     // En combate activo
    Retreating = 3,   // En retirada
    LowSupply = 4,    // Suministro bajo por escasez económica
    OutOfCombat = 5,  // Fuera de combate (recuperación/deshabilitada)
    Destroyed = 6     // Destruida
};

/// Estado explícito de una operación anfibia (embarque / transporte / desembarco).
enum class AmphibiousState : std::uint8_t {
    None = 0,              // Sin operación anfibia
    PreparingEmbark = 1,   // Preparando embarque en costa
    Embarked = 2,          // Embarcada en buque de transporte
    PreparingLanding = 3,  // Preparando desembarco
    Landing = 4,           // Desembarcando en costa
    Interrupted = 5,       // Desembarco o embarque interrumpido
    Completed = 6          // Desembarco completado
};

/// Tipos de terreno y condición geográfica que modifican movimiento y combate.
enum class TerrainType : std::uint8_t {
    Plains = 0,        // Llanuras
    Forest = 1,        // Bosques
    Mountains = 2,     // Montañas
    RiverCrossing = 3, // Ríos / paso fluvial
    Coast = 4,         // Costas
    Urban = 5,         // Territorios urbanos
    Island = 6         // Territorios insulares
};

/// Banderas compactas de terreno por provincia (bitmask uint8_t).
enum TerrainFlag : std::uint8_t {
    kTerrainNone = 0U,
    kTerrainPlains = 1U << 0U,
    kTerrainForest = 1U << 1U,
    kTerrainMountains = 1U << 2U,
    kTerrainRiver = 1U << 3U,
    kTerrainCoast = 1U << 4U,
    kTerrainUrban = 1U << 5U,
    kTerrainIsland = 1U << 6U
};

/// Política configurable ante incapacidad económica de cubrir mantenimiento militar.
enum class UpkeepShortagePolicy : std::uint8_t {
    MoralePenalty = 0,         // Penaliza moral y organización diaria
    MoraleAndHpAttrition = 1,  // Penaliza moral y aplica desgaste gradual de salud
    ReduceEfficiency = 2       // Reduce eficacia y marca estado LowSupply
};

/// Resultado posible de un enfrentamiento o bombardeo.
enum class BattleOutcome : std::uint8_t {
    Ongoing = 0,
    AttackerVictory = 1,
    DefenderVictory = 2,
    AttackerRetreat = 3,
    DefenderRetreat = 4,
    RangedBombardment = 5,
    MutualExhaustion = 6
};

inline const char* domain_name_es(UnitDomain d) noexcept {
    switch (d) {
        case UnitDomain::Land:  return "Terrestre";
        case UnitDomain::Naval: return "Naval";
        case UnitDomain::Air:   return "Aéreo";
        default:                return "Desconocido";
    }
}

inline const char* operational_state_es(OperationalState st) noexcept {
    switch (st) {
        case OperationalState::Active:      return "Activa";
        case OperationalState::InTransit:   return "En tránsito";
        case OperationalState::InCombat:    return "En combate";
        case OperationalState::Retreating:  return "En retirada";
        case OperationalState::LowSupply:   return "Suministro bajo";
        case OperationalState::OutOfCombat: return "Fuera de combate";
        case OperationalState::Destroyed:   return "Destruida";
        default:                            return "Desconocido";
    }
}

inline const char* amphibious_state_es(AmphibiousState st) noexcept {
    switch (st) {
        case AmphibiousState::None:             return "Ninguna";
        case AmphibiousState::PreparingEmbark:  return "Preparando embarque";
        case AmphibiousState::Embarked:         return "Embarcada";
        case AmphibiousState::PreparingLanding: return "Preparando desembarco";
        case AmphibiousState::Landing:          return "Desembarcando";
        case AmphibiousState::Interrupted:      return "Desembarco interrumpido";
        case AmphibiousState::Completed:        return "Desembarco completado";
        default:                                return "Desconocido";
    }
}

inline const char* terrain_name_es(TerrainType t) noexcept {
    switch (t) {
        case TerrainType::Plains:        return "Llanura";
        case TerrainType::Forest:        return "Bosque";
        case TerrainType::Mountains:     return "Montaña";
        case TerrainType::RiverCrossing: return "Río";
        case TerrainType::Coast:         return "Costa";
        case TerrainType::Urban:         return "Urbano";
        case TerrainType::Island:        return "Insular";
        default:                         return "Desconocido";
    }
}

inline const char* battle_outcome_es(BattleOutcome out) noexcept {
    switch (out) {
        case BattleOutcome::Ongoing:           return "En curso";
        case BattleOutcome::AttackerVictory:   return "Victoria atacante";
        case BattleOutcome::DefenderVictory:   return "Victoria defensora";
        case BattleOutcome::AttackerRetreat:   return "Retirada atacante";
        case BattleOutcome::DefenderRetreat:   return "Retirada defensora";
        case BattleOutcome::RangedBombardment: return "Bombardeo a distancia";
        case BattleOutcome::MutualExhaustion:  return "Desgaste mutuo";
        default:                               return "Desconocido";
    }
}

/// Definición parametrizable de una categoría de unidad (basada en datos).
struct UnitDefinition {
    UnitType type = UnitType::Infantry;
    UnitDomain domain = UnitDomain::Land;
    const char* name_es = "";
    const char* short_code = "";
    const char* description_es = "";
    bool is_mechanical = false;
    bool requires_coast = false;
    std::int32_t max_hp = 100;
    std::int32_t attack = 10;
    std::int32_t defense = 10;
    std::int32_t speed_px_per_hour = 10; // Píxeles de mapa por hora mundial
    std::uint8_t range_hops = 0;         // 0 = cuerpo a cuerpo; 1+ = ataque a distancia por saltos
    std::int32_t air_attack_bonus_pct = 0;
    std::int32_t anti_sub_bonus_pct = 0;
    std::int32_t production_time_seconds = 3600;
    /// Capacidad de carga anfibia que aporta cada unidad (ej.: Transporte = 8).
    std::int32_t transport_capacity = 0;
    /// Espacio de carga que ocupa cada unidad al embarcarse (0 = no embarcable).
    std::int32_t cargo_weight = 0;
    /// Coste de reclutamiento/fabricación por unidad [ALI, MAD, HIE, CAR, PET, DIN].
    std::array<std::int64_t, economy::kResourceCount> build_cost = {};
    /// Mantenimiento diario por unidad [ALI, MAD, HIE, CAR, PET, DIN].
    std::array<std::int64_t, economy::kResourceCount> upkeep_per_cycle = {};
};

/// Modificadores porcentuales enteros (100 = 1.00x) por tipo de terreno.
struct TerrainModifier {
    TerrainType type = TerrainType::Plains;
    std::int32_t land_speed_pct = 100;
    std::int32_t attacker_power_pct = 100;
    std::int32_t defender_power_pct = 100;
    std::int32_t ranged_defense_pct = 100;
};

/// Información geográfica y militar asociada a cada provincia del mundo activo.
struct ProvinceTerrainInfo {
    std::uint16_t province_id = world::kNoProvince;
    TerrainType primary_terrain = TerrainType::Plains;
    std::uint8_t flags = kTerrainPlains;
    bool has_verified_relief = false; // False en mapas reales si no hay DEM verificado
    bool has_verified_forest = false;
    bool has_verified_urban = false;
};

/// Infraestructura provincial construida con recursos y tiempo reales (cero aceleración de pago).
struct ProvinceInfrastructure {
    std::uint16_t province_id = world::kNoProvince;
    bool has_railroad = false;
    bool railroad_building = false;
    simulation::WorldTime railroad_complete_time = 0;
    simulation::EventId railroad_event_id = simulation::kInvalidEventId;
    std::int64_t railroad_token = 0;

    bool has_harbor = false;
    bool harbor_building = false;
    simulation::WorldTime harbor_complete_time = 0;
    simulation::EventId harbor_event_id = simulation::kInvalidEventId;
    std::int64_t harbor_token = 0;
};

/// Configuración integral y editable del sistema militar (sin números mágicos dispersos).
struct MilitaryConfig {
    std::array<UnitDefinition, kUnitTypeCount> units = {};
    std::array<TerrainModifier, kTerrainTypeCount> terrains = {};

    // Reglas de eficiencia de pila (inspiradas en doctrina estratégica 20/50)
    std::int32_t stack_full_efficiency_units = 20;
    std::int32_t stack_zero_efficiency_units = 50;

    // Parámetros de combate determinista
    std::int64_t combat_round_seconds = simulation::kSecondsPerHour; // 1 hora mundial por ronda
    std::int32_t combat_variance_pct = 10;     // Variación aleatoria controlada +/-10%
    std::int32_t damage_scale_pct = 24;        // Escala de daño por ronda (evita batallas instantáneas o eternas)
    std::int32_t combined_arms_bonus_pct = 12; // Bono por combinar infantería con apoyo blindado/artillería
    std::int32_t unscreened_artillery_penalty_pct = 25;
    std::int32_t amphibious_penalty_pct = 50;  // Penalización si ataca isla/costa sin ventaja naval

    // Moral y organización
    std::int32_t initial_morale = 80;
    std::int32_t initial_organization = 85;
    std::int32_t retreat_morale_threshold = 22;
    std::int32_t morale_loss_per_round = 3;
    std::int32_t isolation_morale_penalty = 5;
    std::int32_t victory_morale_gain = 6;
    std::int32_t defeat_morale_loss = 12;
    std::int32_t org_recovery_per_day = 8;
    std::int32_t morale_recovery_per_day = 4;

    // Economía y mantenimiento
    std::int64_t upkeep_cycle_seconds = simulation::kSecondsPerDay;
    UpkeepShortagePolicy shortage_policy = UpkeepShortagePolicy::MoraleAndHpAttrition;
    std::int32_t shortage_morale_penalty = 10;
    std::int32_t shortage_hp_attrition_pct = 5;

    // Límite operativo aéreo en píxeles de mapa para un salto directo
    std::int32_t max_air_hop_distance_px = 260;
    // Límite de alcance de navegación costera directa en píxeles si no son adyacentes
    std::int32_t max_naval_hop_distance_px = 180;

    // Parámetros configurables de transporte y desembarco anfibio
    std::int64_t embark_time_seconds = 1800;              // 30 min para embarcar tropas en costa
    std::int64_t disembark_time_seconds = 10800;          // 3 h para desembarcar en costa amiga
    std::int32_t hostile_landing_extra_time_pct = 50;     // +50 % de tiempo si la costa es enemiga
    std::int32_t landing_defender_vulnerability_pct = 35; // +35 % daño recibido por buques/tropas al desembarcar
    std::int32_t landing_attacker_power_pct = 75;         // 75 % potencia ofensiva en asalto anfibio
    std::int32_t sinking_cargo_loss_pct = 75;             // 75 % bajas de tropas embarcadas si se hunde el transporte
    std::int32_t sinking_morale_penalty = 30;             // Penalización moral para supervivientes de un hundimiento
    std::int32_t embark_damage_spill_pct = 25;            // 25 % del daño recibido por un transporte afecta a su carga

    // Reglas de movimiento entre regiones, daño, marcha forzada e infraestructura anti-P2W
    std::int32_t own_territory_speed_pct = 100;
    std::int32_t allied_territory_speed_pct = 75;
    std::int32_t enemy_territory_speed_pct = 35; // -65 % de velocidad en territorio enemigo o sin paso
    std::int32_t low_hp_slowdown_threshold_pct = 80;
    std::int32_t low_hp_min_speed_pct = 50;

    std::int32_t forced_march_speed_bonus_pct = 50; // +50 % velocidad en tierra
    std::int64_t forced_march_tick_seconds = simulation::kSecondsPerHour;
    std::int32_t forced_march_hp_attrition_pct = 5; // 5 % de salud máx por hora en tránsito
    std::int32_t forced_march_org_loss_per_hour = 2;
    std::int32_t forced_march_min_hp_pct = 30; // Se detiene automáticamente al <= 30 % salud

    std::int32_t railroad_speed_pct = 250; // +150 % velocidad sobre ferrocarril alimentado
    std::int64_t railroad_build_time_seconds = 64800; // 18 h de construcción real
    std::array<std::int64_t, economy::kResourceCount> railroad_build_cost = {0, 18, 24, 16, 0, 120};
    std::array<std::int64_t, economy::kResourceCount> railroad_upkeep_per_day = {0, 0, 0, 5, 0, 2};

    std::int32_t harbor_amphibious_time_pct = 50; // 50 % tiempo de embarque y desembarco
    std::int64_t harbor_build_time_seconds = 43200; // 12 h de construcción real
    std::array<std::int64_t, economy::kResourceCount> harbor_build_cost = {0, 24, 16, 6, 0, 100};
};

/// Grupo de unidades del mismo tipo agrupadas dentro de un ejército.
struct UnitGroup {
    std::uint32_t unit_id = kInvalidMilitaryId;
    std::uint8_t owner_nation = world::kNoNation;
    UnitType type = UnitType::Infantry;
    std::int32_t quantity = 0;
    std::int32_t hp_total = 0;
    std::int32_t experience = 0; // 0..100 (se conserva durante embarque y desembarco)
    OperationalState state = OperationalState::Active;
};

/// Fuerza terrestre embarcada dentro de una flota de transporte.
/// Mientras permanece aquí, sus unidades no existen duplicadas en tierra.
struct EmbarkedForce {
    std::uint32_t army_id = kInvalidMilitaryId; // ID estable de la fuerza terrestre transportada
    std::string name;
    std::uint8_t owner_nation = world::kNoNation;
    std::int32_t morale = 80;
    std::int32_t organization = 85;
    std::int32_t experience = 0;
    std::int32_t supply_pct = 100;
    AmphibiousState amphibious_state = AmphibiousState::Embarked;
    std::vector<UnitGroup> units;

    std::int32_t total_quantity() const noexcept {
        std::int32_t sum = 0;
        for (const UnitGroup& g : units) sum += g.quantity;
        return sum;
    }

    std::int32_t total_hp() const noexcept {
        std::int32_t sum = 0;
        for (const UnitGroup& g : units) sum += g.hp_total;
        return sum;
    }

    std::int32_t cargo_weight_used(const MilitaryConfig& cfg) const noexcept {
        std::int32_t sum = 0;
        for (const UnitGroup& g : units) {
            if (g.quantity > 0 && g.hp_total > 0) {
                sum += g.quantity * cfg.units[static_cast<std::size_t>(g.type)].cargo_weight;
            }
        }
        return sum;
    }
};

/// Operación anfibia activa programada por evento discreto.
struct AmphibiousOperation {
    std::uint32_t op_id = kInvalidMilitaryId;
    bool is_disembark = false; // false = embarque, true = desembarco
    std::uint32_t transport_army_id = kInvalidMilitaryId;
    std::uint32_t land_army_id = kInvalidMilitaryId;
    std::uint16_t province_id = world::kNoProvince;
    UnitType unit_type = UnitType::Infantry;
    std::int32_t requested_quantity = 0; // 0 = fuerza completa
    bool hostile_landing = false;
    AmphibiousState state = AmphibiousState::None;
    simulation::WorldTime start_time = 0;
    simulation::WorldTime eta_time = 0;
    std::int64_t token = 0;
    simulation::EventId event_id = simulation::kInvalidEventId;
};

/// Ejército compuesto por uno o varios grupos de unidades del mismo dominio.
struct Army {
    std::uint32_t id = kInvalidMilitaryId;
    std::string name;
    std::uint8_t owner_nation = world::kNoNation;
    UnitDomain domain = UnitDomain::Land;

    std::uint16_t location_province = world::kNoProvince;
    std::uint16_t origin_province = world::kNoProvince;
    std::uint16_t destination_province = world::kNoProvince;
    std::vector<std::uint16_t> route;
    std::size_t route_index = 0;
    // Estado de navegación estrictamente marítima (solo unidades navales)
    std::uint32_t naval_node_id = kInvalidNavalNode;
    float nav_x = 0.0f;
    float nav_y = 0.0f;
    std::vector<std::uint32_t> naval_route;
    std::size_t naval_route_index = 0;
    float hop_start_x = 0.0f;
    float hop_start_y = 0.0f;
    float hop_end_x = 0.0f;
    float hop_end_y = 0.0f;
    simulation::WorldTime move_start_time = 0;
    simulation::WorldTime move_eta_time = 0;
    std::int64_t move_token = 0;
    simulation::EventId move_event_id = simulation::kInvalidEventId;

    std::int32_t morale = 80;       // 0..100
    std::int32_t organization = 85; // 0..100
    std::int32_t experience = 0;    // 0..100
    std::int32_t supply_pct = 100;  // 0..100
    bool isolated = false;
    bool forced_march = false;
    std::int64_t forced_march_token = 0;
    simulation::EventId forced_march_event_id = simulation::kInvalidEventId;
    OperationalState state = OperationalState::Active;
    AmphibiousState amphibious_state = AmphibiousState::None;
    std::uint32_t active_battle_id = kInvalidMilitaryId;
    std::uint32_t linked_transport_id = kInvalidMilitaryId; // Solo si prepara embarque

    std::vector<UnitGroup> units;
    std::vector<EmbarkedForce> embarked_forces; // Carga embarcada en flotas con transportes
    std::int32_t total_losses = 0;

    std::int32_t transport_capacity_total(const MilitaryConfig& cfg) const noexcept {
        std::int32_t sum = 0;
        for (const UnitGroup& g : units) {
            if (g.quantity > 0 && g.hp_total > 0) {
                sum += g.quantity * cfg.units[static_cast<std::size_t>(g.type)].transport_capacity;
            }
        }
        return sum;
    }

    std::int32_t cargo_used(const MilitaryConfig& cfg) const noexcept {
        std::int32_t sum = 0;
        for (const EmbarkedForce& ef : embarked_forces) {
            sum += ef.cargo_weight_used(cfg);
        }
        return sum;
    }

    std::int32_t embarked_unit_count() const noexcept {
        std::int32_t sum = 0;
        for (const EmbarkedForce& ef : embarked_forces) {
            sum += ef.total_quantity();
        }
        return sum;
    }

    bool is_carrying_troops() const noexcept {
        return embarked_unit_count() > 0;
    }

    std::int32_t total_quantity() const noexcept {
        std::int32_t sum = 0;
        for (const UnitGroup& g : units) {
            sum += g.quantity;
        }
        return sum;
    }

    std::int32_t total_hp() const noexcept {
        std::int32_t sum = 0;
        for (const UnitGroup& g : units) {
            sum += g.hp_total;
        }
        return sum;
    }

    std::int32_t max_hp_total(const MilitaryConfig& cfg) const noexcept {
        std::int32_t sum = 0;
        for (const UnitGroup& g : units) {
            sum += g.quantity * cfg.units[static_cast<std::size_t>(g.type)].max_hp;
        }
        return sum;
    }

    bool is_alive() const noexcept {
        return state != OperationalState::Destroyed && total_quantity() > 0;
    }
};

/// Orden activa de reclutamiento o fabricación en curso.
struct ProductionOrder {
    std::uint32_t order_id = kInvalidMilitaryId;
    std::uint8_t nation_id = world::kNoNation;
    std::uint16_t province_id = world::kNoProvince;
    UnitType unit_type = UnitType::Infantry;
    std::int32_t quantity = 0;
    simulation::WorldTime start_time = 0;
    simulation::WorldTime completion_time = 0;
    simulation::EventId event_id = simulation::kInvalidEventId;
    std::array<std::int64_t, economy::kResourceCount> paid_cost = {};
};

/// Enfrentamiento activo procesado por eventos discretos.
struct ActiveBattle {
    std::uint32_t battle_id = kInvalidMilitaryId;
    std::uint16_t province_id = world::kNoProvince;
    std::uint32_t attacker_army_id = kInvalidMilitaryId;
    std::uint32_t defender_army_id = kInvalidMilitaryId;
    std::uint8_t attacker_nation = world::kNoNation;
    std::uint8_t defender_nation = world::kNoNation;
    UnitDomain domain = UnitDomain::Land;
    TerrainType terrain = TerrainType::Plains;
    std::int32_t defender_bonus_pct = 0;
    std::int32_t rounds = 0;
    std::int64_t round_token = 0;
    simulation::WorldTime start_time = 0;
    std::int32_t attacker_morale_start = 0;
    std::int32_t defender_morale_start = 0;
    std::array<std::int32_t, kUnitTypeCount> attacker_losses = {};
    std::array<std::int32_t, kUnitTypeCount> defender_losses = {};
    bool is_amphibious_assault = false;
    bool target_is_landing = false;
    simulation::EventId next_event_id = simulation::kInvalidEventId;
};

/// Informe histórico compacto de batalla o bombardeo.
struct BattleReport {
    std::uint32_t battle_id = kInvalidMilitaryId;
    std::uint16_t province_id = world::kNoProvince;
    std::uint16_t target_province_id = world::kNoProvince;
    UnitDomain domain = UnitDomain::Land;
    bool is_ranged_strike = false;
    std::uint8_t attacker_nation = world::kNoNation;
    std::uint8_t defender_nation = world::kNoNation;
    std::uint32_t attacker_army_id = kInvalidMilitaryId;
    std::uint32_t defender_army_id = kInvalidMilitaryId;
    simulation::WorldTime start_time = 0;
    simulation::WorldTime end_time = 0;
    std::int32_t rounds = 0;
    TerrainType terrain = TerrainType::Plains;
    std::int32_t defender_bonus_pct = 0;
    std::int32_t attacker_morale_start = 0;
    std::int32_t defender_morale_start = 0;
    std::array<std::int32_t, kUnitTypeCount> attacker_losses = {};
    std::array<std::int32_t, kUnitTypeCount> defender_losses = {};
    std::int32_t attacker_total_lost = 0;
    std::int32_t defender_total_lost = 0;
    BattleOutcome outcome = BattleOutcome::Ongoing;
    bool province_captured = false;
    bool is_amphibious_assault = false;
    std::int32_t embarked_casualties = 0;
};

/// Registro histórico de cambio territorial por ocupación militar.
struct TerritoryChangeRecord {
    std::uint32_t change_id = kInvalidMilitaryId;
    simulation::WorldTime world_time = 0;
    std::uint16_t province_id = world::kNoProvince;
    std::uint8_t previous_owner = world::kNoNation;
    std::uint8_t new_owner = world::kNoNation;
    std::uint32_t army_id = kInvalidMilitaryId;
    std::uint32_t battle_id = kInvalidMilitaryId;
};

/// Diagnósticos de rendimiento e integridad del sistema militar.
struct MilitaryDiagnostics {
    std::uint64_t total_units_created = 0;
    std::uint64_t total_units_destroyed = 0;
    std::uint64_t armies_created = 0;
    std::uint64_t armies_merged = 0;
    std::uint64_t armies_split = 0;
    std::uint64_t moves_ordered = 0;
    std::uint64_t moves_completed = 0;
    std::uint64_t moves_cancelled = 0;
    std::uint64_t invalid_routes_rejected = 0;
    std::uint64_t battles_started = 0;
    std::uint64_t battles_finished = 0;
    std::uint64_t ranged_strikes = 0;
    std::uint64_t retreats_triggered = 0;
    std::uint64_t occupations_completed = 0;
    std::uint64_t upkeep_cycles = 0;
    std::uint64_t upkeep_shortages = 0;
    std::uint64_t insufficient_funds_rejections = 0;
    std::uint64_t embark_completed = 0;
    std::uint64_t embark_rejected = 0;
    std::uint64_t disembark_completed = 0;
    std::uint64_t amphibious_interrupted = 0;
    std::uint64_t embarked_losses_from_sinking = 0;
    std::uint64_t forced_marches_activated = 0;
    std::uint64_t forced_march_ticks = 0;
    std::uint64_t neutral_trespass_wars = 0;
    std::uint64_t railroads_built = 0;
    std::uint64_t harbors_built = 0;
    std::uint64_t last_event_us = 0;
    std::uint64_t military_checksum = 0;
};

/// Instantánea compacta serializable del estado de carga y operaciones anfibias
/// preparada para futura integración con el sistema de guardado/carga.
struct MilitaryTransportSnapshot {
    std::uint32_t fleet_army_id = kInvalidMilitaryId;
    std::vector<EmbarkedForce> embarked_forces;
    AmphibiousState fleet_state = AmphibiousState::None;
};

/// Desglose legible de fuerza militar calculada para un ejército.
struct ArmyStrengthBreakdown {
    std::int32_t raw_attack = 0;
    std::int32_t raw_defense = 0;
    std::int32_t effective_attack = 0;
    std::int32_t effective_defense = 0;
    std::int32_t stack_efficiency_pct = 100;
    std::int32_t morale_factor_pct = 100;
    std::int32_t combined_arms_pct = 0;
    std::int32_t terrain_attack_pct = 100;
    std::int32_t terrain_defense_pct = 100;
    std::int32_t max_range_hops = 0;
    std::int32_t slowest_speed_px_h = 0;
};

} // namespace engine::military

#endif // ENGINE_MILITARY_MILITARY_TYPES_HPP
