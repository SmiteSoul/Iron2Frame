#ifndef ENGINE_AI_AI_TYPES_HPP
#define ENGINE_AI_AI_TYPES_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "engine/economy/economy_types.hpp"
#include "engine/military/military_types.hpp"
#include "engine/simulation/simulation_event.hpp"
#include "engine/simulation/world_clock.hpp"
#include "engine/world/world_types.hpp"

namespace engine::ai {

/// Identificador único del subsistema de IA, diplomacia e inteligencia en SimulationScheduler.
constexpr std::uint16_t kAISubsystemId = 400U;

/// Tipos de evento discretos del sistema de IA (rango CustomStart + 30..36, sin colisiones).
constexpr simulation::EventType kAITacticalEvalEvent =
    static_cast<simulation::EventType>(static_cast<std::uint16_t>(simulation::EventType::CustomStart) + 30U);
constexpr simulation::EventType kAIMilitaryEvalEvent =
    static_cast<simulation::EventType>(static_cast<std::uint16_t>(simulation::EventType::CustomStart) + 31U);
constexpr simulation::EventType kAIEconomicEvalEvent =
    static_cast<simulation::EventType>(static_cast<std::uint16_t>(simulation::EventType::CustomStart) + 32U);
constexpr simulation::EventType kAIDiplomaticEvalEvent =
    static_cast<simulation::EventType>(static_cast<std::uint16_t>(simulation::EventType::CustomStart) + 33U);
constexpr simulation::EventType kAIIntelEvalEvent =
    static_cast<simulation::EventType>(static_cast<std::uint16_t>(simulation::EventType::CustomStart) + 34U);
constexpr simulation::EventType kAIStrategicEvalEvent =
    static_cast<simulation::EventType>(static_cast<std::uint16_t>(simulation::EventType::CustomStart) + 35U);
constexpr simulation::EventType kAIEspionageCompleteEvent =
    static_cast<simulation::EventType>(static_cast<std::uint16_t>(simulation::EventType::CustomStart) + 36U);

constexpr std::size_t kMaxAINations = 16U;
constexpr std::size_t kPersonalityCount = 7U;
constexpr std::size_t kDiplomaticStateCount = 6U;
constexpr std::size_t kGoalTypeCount = 10U;
constexpr std::size_t kDecisionLogCapacity = 24U;
constexpr std::size_t kDiplomaticLogCapacity = 32U;
constexpr std::size_t kIntelLogCapacity = 24U;
constexpr std::size_t kMaxCampaignsPerNation = 4U;
constexpr std::size_t kMaxDoctrinePrinciples = 64U;
constexpr std::size_t kMaxObservedContacts = 48U;

// ============================================================================
// Personalidad estratégica
// ============================================================================

enum class PersonalityType : std::uint8_t {
    Expansionist = 0, // Expansionista
    Defensive = 1,    // Defensiva
    Industrial = 2,   // Industrial
    Militarist = 3,   // Militarista
    Diplomatic = 4,   // Diplomática
    Opportunist = 5,  // Oportunista
    Balanced = 6      // Equilibrada
};

inline const char* personality_name_es(PersonalityType p) noexcept {
    switch (p) {
        case PersonalityType::Expansionist: return "Expansionista";
        case PersonalityType::Defensive:    return "Defensiva";
        case PersonalityType::Industrial:   return "Industrial";
        case PersonalityType::Militarist:   return "Militarista";
        case PersonalityType::Diplomatic:   return "Diplomática";
        case PersonalityType::Opportunist:  return "Oportunista";
        case PersonalityType::Balanced:     return "Equilibrada";
        default:                            return "Desconocida";
    }
}

/// Pesos dinámicos (0..200, 100 = neutro) derivados del perfil y su evolución moderada.
struct PersonalityWeights {
    std::int32_t expansion = 100;
    std::int32_t defense = 100;
    std::int32_t economy = 100;
    std::int32_t military = 100;
    std::int32_t diplomacy = 100;
    std::int32_t opportunism = 100;
    std::int32_t espionage = 100;
    std::int32_t risk_tolerance = 100;
};

// ============================================================================
// Diplomacia
// ============================================================================

enum class DiplomaticState : std::uint8_t {
    War = 0,            // Guerra
    Ceasefire = 1,      // Alto el fuego / embargo frío
    Neutral = 2,        // Paz neutral
    NonAggression = 3,  // Pacto de no agresión
    RightOfPassage = 4, // Derecho de paso
    Alliance = 5        // Alianza
};

inline const char* diplomatic_state_es(DiplomaticState st) noexcept {
    switch (st) {
        case DiplomaticState::War:            return "Guerra";
        case DiplomaticState::Ceasefire:      return "Alto el fuego";
        case DiplomaticState::Neutral:        return "Paz neutral";
        case DiplomaticState::NonAggression:  return "No agresión";
        case DiplomaticState::RightOfPassage: return "Derecho de paso";
        case DiplomaticState::Alliance:       return "Alianza";
        default:                              return "Desconocido";
    }
}

enum class DiplomaticProposalKind : std::uint8_t {
    Peace = 0,
    Ceasefire = 1,
    NonAggression = 2,
    RightOfPassage = 3,
    Alliance = 4
};

inline const char* proposal_kind_es(DiplomaticProposalKind k) noexcept {
    switch (k) {
        case DiplomaticProposalKind::Peace:          return "Tratado de paz";
        case DiplomaticProposalKind::Ceasefire:      return "Alto el fuego";
        case DiplomaticProposalKind::NonAggression:  return "Pacto de no agresión";
        case DiplomaticProposalKind::RightOfPassage: return "Derecho de paso";
        case DiplomaticProposalKind::Alliance:       return "Alianza formal";
        default:                                     return "Acuerdo";
    }
}

struct DiplomaticRelation {
    DiplomaticState state = DiplomaticState::Neutral;
    std::int32_t opinion = 0;            // -100..100
    std::int32_t trust = 60;             // 0..100
    std::int32_t border_friction = 0;    // 0..100
    std::uint32_t shared_borders = 0;
    std::uint16_t treaties_honored = 0;
    std::uint16_t treaties_broken = 0;
    std::uint16_t wars_fought = 0;
    simulation::WorldTime last_change_time = 0;
    simulation::WorldTime cooldown_until = 0;
    bool last_war_was_surprise = false;
};

struct DiplomaticProposal {
    std::uint32_t proposal_id = 0;
    std::uint8_t from_nation = world::kNoNation;
    std::uint8_t to_nation = world::kNoNation;
    DiplomaticProposalKind kind = DiplomaticProposalKind::NonAggression;
    simulation::WorldTime created_time = 0;
    simulation::WorldTime expires_time = 0;
    bool active = false;
    char reason[128] = {};
};

struct DiplomaticEventRecord {
    simulation::WorldTime world_time = 0;
    std::uint8_t nation_a = world::kNoNation;
    std::uint8_t nation_b = world::kNoNation;
    DiplomaticState new_state = DiplomaticState::Neutral;
    bool is_betrayal = false;
    char summary[144] = {};
};

// ============================================================================
// Inteligencia, espionaje y niebla de guerra
// ============================================================================

enum class KnowledgeLevel : std::uint8_t {
    Unknown = 0,   // Desconocido
    Estimated = 1, // Estimado
    Observed = 2,  // Observado
    Exact = 3      // Exacto
};

inline const char* knowledge_level_es(KnowledgeLevel lvl) noexcept {
    switch (lvl) {
        case KnowledgeLevel::Unknown:   return "Desconocido";
        case KnowledgeLevel::Estimated: return "Estimado";
        case KnowledgeLevel::Observed:  return "Observado";
        case KnowledgeLevel::Exact:     return "Exacto";
        default:                        return "Desconocido";
    }
}

enum class EspionageOpType : std::uint8_t {
    MilitaryRecon = 0, // Reconocimiento militar
    EconomicIntel = 1, // Inteligencia económica
    CounterIntel = 2,  // Contraespionaje
    Sabotage = 3       // Sabotaje económico
};

inline const char* espionage_op_es(EspionageOpType t) noexcept {
    switch (t) {
        case EspionageOpType::MilitaryRecon: return "Reconocimiento militar";
        case EspionageOpType::EconomicIntel: return "Inteligencia económica";
        case EspionageOpType::CounterIntel:  return "Contraespionaje";
        case EspionageOpType::Sabotage:      return "Sabotaje";
        default:                             return "Operación";
    }
}

struct EspionageOpConfig {
    std::int64_t money_cost = 60;
    std::int64_t duration_seconds = simulation::kSecondsPerDay;
    std::int32_t base_success_pct = 65;
    std::int32_t base_detection_pct = 25;
};

struct ActiveEspionageOp {
    std::uint32_t op_id = 0;
    std::uint8_t actor_nation = world::kNoNation;
    std::uint8_t target_nation = world::kNoNation;
    std::uint16_t target_province = world::kNoProvince;
    EspionageOpType type = EspionageOpType::MilitaryRecon;
    simulation::WorldTime start_time = 0;
    simulation::WorldTime completion_time = 0;
    simulation::EventId event_id = simulation::kInvalidEventId;
    bool active = false;
};

struct ProvinceIntel {
    std::uint16_t province_id = world::kNoProvince;
    std::uint8_t observed_owner = world::kNoNation;
    KnowledgeLevel level = KnowledgeLevel::Unknown;
    std::int32_t estimated_strength = 0;
    std::int32_t estimated_units = 0;
    std::int32_t confidence_pct = 0; // 0..100
    simulation::WorldTime last_updated = 0;
};

struct ForeignNationIntel {
    std::uint8_t nation_id = world::kNoNation;
    KnowledgeLevel level = KnowledgeLevel::Unknown;
    std::int32_t estimated_total_strength = 0;
    std::int32_t estimated_army_count = 0;
    std::int32_t estimated_naval_count = 0;
    std::int32_t estimated_economy_health = 0; // -100..100
    std::int64_t estimated_money = 0;
    std::int64_t estimated_food = 0;
    std::int32_t war_prep_score = 0;           // 0..100
    std::int32_t confidence_pct = 0;           // 0..100
    std::int32_t counter_intel_level = 0;      // 0..100 (solo propio)
    simulation::WorldTime last_updated = 0;
};

struct ObservedArmyContact {
    std::uint32_t army_id_hint = 0;
    std::uint8_t owner_nation = world::kNoNation;
    std::uint16_t province_id = world::kNoProvince;
    military::UnitDomain domain = military::UnitDomain::Land;
    std::int32_t estimated_strength = 0;
    std::int32_t estimated_units = 0;
    std::int32_t confidence_pct = 0;
    simulation::WorldTime last_seen_time = 0;
    bool moving_toward_us = false;
};

struct IntelEventRecord {
    simulation::WorldTime world_time = 0;
    std::uint8_t actor_nation = world::kNoNation;
    std::uint8_t target_nation = world::kNoNation;
    EspionageOpType op_type = EspionageOpType::MilitaryRecon;
    bool succeeded = false;
    bool detected = false;
    char summary[144] = {};
};

// ============================================================================
// Biblioteca de doctrina estratégica
// ============================================================================

enum class DoctrineCategory : std::uint8_t {
    Economy = 0,     // Economía de guerra
    Defense = 1,     // Defensa
    Offense = 2,     // Ofensiva
    Diplomacy = 3,   // Diplomacia
    Logistics = 4,   // Logística
    Naval = 5,       // Guerra naval y anfibia
    Intelligence = 6 // Inteligencia y contrainteligencia
};

inline const char* doctrine_category_es(DoctrineCategory c) noexcept {
    switch (c) {
        case DoctrineCategory::Economy:      return "Economía";
        case DoctrineCategory::Defense:      return "Defensa";
        case DoctrineCategory::Offense:      return "Ofensiva";
        case DoctrineCategory::Diplomacy:    return "Diplomacia";
        case DoctrineCategory::Logistics:    return "Logística";
        case DoctrineCategory::Naval:        return "Naval/Anfibia";
        case DoctrineCategory::Intelligence: return "Inteligencia";
        default:                             return "General";
    }
}

struct DoctrineEntry {
    std::uint16_t id = 0;
    DoctrineCategory category = DoctrineCategory::Defense;
    std::string name;
    std::string description;
    std::string source;
    std::string author_or_institution;
    std::string publication_date;
    std::string context;
    std::string preconditions;
    std::string expected_benefits;
    std::string risks;
    std::string limitations;
    std::string examples;
    std::int32_t priority = 50;           // 1..100
    std::int32_t confidence_pct = 80;     // 0..100
    /// Efecto orientativo de puntuación cuando se cumple el contexto (-40..+40).
    std::int32_t score_modifier = 0;
    /// Código corto de condición evaluable por DoctrineManager.
    std::string rule_key;
};

/// Contexto compacto consultado por DoctrineManager antes de aplicar un principio.
struct DoctrineEvalContext {
    bool economic_crisis = false;
    bool food_shortage = false;
    bool energy_shortage = false;
    bool at_war = false;
    bool multi_front = false;
    bool has_reserves = true;
    bool has_superiority = false;
    bool outnumbered = false;
    bool capital_threatened = false;
    bool amphibious_ready = false;
    bool target_has_escort_threat = false;
    bool low_popularity = false;
    bool oversized_stack = false;
    bool surprise_attack = false;
    bool flanking_exposed = false;
};

// ============================================================================
// Objetivos, decisiones, amenazas y campañas
// ============================================================================

enum class GoalType : std::uint8_t {
    AvoidEconomicCrisis = 0,
    SecureScarceResource = 1,
    DefendStrategicProvince = 2,
    ReinforceVulnerableBorder = 3,
    ConquerImportantRegion = 4,
    EliminateMilitaryThreat = 5,
    SeekAlly = 6,
    AvoidTwoFrontWar = 7,
    PrepareNavalInvasion = 8,
    RecoverFromDefeat = 9
};

inline const char* goal_type_es(GoalType g) noexcept {
    switch (g) {
        case GoalType::AvoidEconomicCrisis:       return "Evitar crisis económica";
        case GoalType::SecureScarceResource:      return "Asegurar recurso escaso";
        case GoalType::DefendStrategicProvince:   return "Defender provincia estratégica";
        case GoalType::ReinforceVulnerableBorder: return "Reforzar frontera vulnerable";
        case GoalType::ConquerImportantRegion:    return "Conquistar región clave";
        case GoalType::EliminateMilitaryThreat:   return "Eliminar amenaza militar";
        case GoalType::SeekAlly:                  return "Conseguir aliado";
        case GoalType::AvoidTwoFrontWar:          return "Evitar guerra en dos frentes";
        case GoalType::PrepareNavalInvasion:      return "Preparar invasión naval";
        case GoalType::RecoverFromDefeat:         return "Recuperarse tras derrota";
        default:                                  return "Objetivo general";
    }
}

enum class GoalStatus : std::uint8_t {
    Active = 0,
    Completed = 1,
    Abandoned = 2
};

struct StrategicGoal {
    std::uint32_t goal_id = 0;
    GoalType type = GoalType::DefendStrategicProvince;
    GoalStatus status = GoalStatus::Active;
    std::int32_t priority_score = 0;
    std::uint8_t target_nation = world::kNoNation;
    std::uint16_t target_province = world::kNoProvince;
    economy::ResourceId target_resource = economy::ResourceId::Food;
    simulation::WorldTime created_time = 0;
    simulation::WorldTime last_eval_time = 0;
    char reason[128] = {};
};

enum class CampaignKind : std::uint8_t {
    BorderDefense = 0,
    ProvinceOffensive = 1,
    IndustrialDefense = 2,
    FlankEnvelope = 3,
    ForceConcentration = 4,
    ReserveGuard = 5,
    AmphibiousInvasion = 6
};

inline const char* campaign_kind_es(CampaignKind k) noexcept {
    switch (k) {
        case CampaignKind::BorderDefense:      return "Defensa fronteriza";
        case CampaignKind::ProvinceOffensive:  return "Ofensiva provincial";
        case CampaignKind::IndustrialDefense:  return "Defensa industrial";
        case CampaignKind::FlankEnvelope:      return "Rodeo de flanco";
        case CampaignKind::ForceConcentration: return "Concentración de fuerzas";
        case CampaignKind::ReserveGuard:       return "Reserva estratégica";
        case CampaignKind::AmphibiousInvasion: return "Invasión anfibia";
        default:                               return "Operación";
    }
}

enum class CampaignStatus : std::uint8_t {
    Planning = 0,
    Gathering = 1,
    Executing = 2,
    Completed = 3,
    Cancelled = 4
};

inline const char* campaign_status_es(CampaignStatus s) noexcept {
    switch (s) {
        case CampaignStatus::Planning:  return "Planificando";
        case CampaignStatus::Gathering: return "Reuniendo fuerzas";
        case CampaignStatus::Executing: return "En ejecución";
        case CampaignStatus::Completed: return "Completada";
        case CampaignStatus::Cancelled: return "Cancelada";
        default:                        return "Inactiva";
    }
}

struct Campaign {
    std::uint32_t campaign_id = 0;
    CampaignKind kind = CampaignKind::BorderDefense;
    CampaignStatus status = CampaignStatus::Planning;
    std::uint8_t target_nation = world::kNoNation;
    std::uint16_t target_province = world::kNoProvince;
    std::uint16_t staging_province = world::kNoProvince;
    std::vector<std::uint32_t> assigned_armies;
    std::uint32_t transport_fleet_id = military::kInvalidMilitaryId;
    std::int32_t required_strength = 0;
    std::int32_t available_strength = 0;
    std::int32_t reserve_strength = 0;
    std::int32_t estimated_risk_pct = 0; // 0..100
    std::int32_t logistics_cost_est = 0;
    bool is_amphibious = false;
    bool embarked = false;
    std::vector<std::uint16_t> approach_route;
    std::vector<std::uint32_t> naval_route;
    simulation::WorldTime started_time = 0;
    simulation::WorldTime last_update_time = 0;
    char start_condition[96] = {};
    char cancel_condition[96] = {};
    char risk_summary[96] = {};
};

struct BorderThreat {
    std::uint16_t own_province = world::kNoProvince;
    std::uint16_t enemy_province = world::kNoProvince;
    std::uint8_t enemy_nation = world::kNoNation;
    std::int32_t known_enemy_strength = 0;
    std::int32_t own_garrison_strength = 0;
    std::int32_t threat_score = 0; // 0..100
    bool is_coastal = false;
    bool is_capital_adjacent = false;
    bool enemy_observed = false;
};

struct ThreatReport {
    std::int32_t total_threat_score = 0;
    std::int32_t active_war_fronts = 0;
    std::int32_t known_enemy_total_strength = 0;
    std::int32_t own_total_strength = 0;
    std::int32_t power_ratio_pct = 100; // propio / enemigo * 100
    bool two_front_risk = false;
    bool capital_in_danger = false;
    bool coastal_landing_threat = false;
    std::uint8_t primary_rival = world::kNoNation;
    std::uint16_t most_threatened_province = world::kNoProvince;
    std::vector<BorderThreat> borders;
};

struct DecisionOption {
    std::string label;
    std::string domain; // "Estrategia", "Economía", "Militar", "Diplomacia", "Inteligencia", "Anfibio"
    std::int32_t base_score = 0;
    std::int32_t economic_score = 0;
    std::int32_t risk_penalty = 0;
    std::int32_t personality_mod = 0;
    std::int32_t doctrine_mod = 0;
    std::int32_t total_score = 0;
    std::string doctrine_used;
    std::string reason_es;
};

struct AIDecisionRecord {
    simulation::WorldTime world_time = 0;
    std::uint8_t nation_id = world::kNoNation;
    std::int32_t winning_score = 0;
    std::int32_t alternatives_evaluated = 0;
    char category[24] = {};
    char doctrine_ref[48] = {};
    char action_summary[160] = {};
    char error_note[96] = {};
};

struct EconomicPlan {
    bool in_crisis = false;
    bool deficit_food = false;
    bool deficit_money = false;
    bool deficit_iron = false;
    bool deficit_oil = false;
    bool deficit_coal = false;
    bool deficit_wood = false;
    bool allow_recruitment = true;
    std::int32_t reserve_ratio_pct = 100;
    std::int32_t upkeep_to_income_pct = 0;
    economy::ResourceId scarce_resource = economy::ResourceId::Food;
    std::uint16_t key_economic_province = world::kNoProvince;
    char summary[128] = {};
};

// ============================================================================
// Evaluación y configuración global de IA
// ============================================================================

struct NationEvaluation {
    std::uint8_t nation_id = world::kNoNation;
    bool alive = false;
    std::int32_t province_count = 0;
    std::int32_t total_units = 0;
    std::int32_t total_strength = 0;
    std::int64_t money_stock = 0;
    std::int64_t food_stock = 0;
    std::int64_t econ_balance = 0;
    std::int32_t shortage_cycles = 0;
    std::int32_t decisions_made = 0;
    std::int32_t units_recruited = 0;
    std::int32_t campaigns_launched = 0;
    std::int32_t campaigns_cancelled = 0;
    std::int32_t diplomatic_actions = 0;
    std::int32_t espionage_ops_run = 0;
    std::int32_t retreats_ordered = 0;
    std::int32_t planning_errors = 0;
    std::int32_t territories_gained = 0;
    std::int32_t territories_lost = 0;
    std::int32_t global_popularity = 60;
    std::int32_t composite_score = 0;
};

struct AIConfig {
    // Intervalos escalonados (en segundos de mundo) — nunca por fotograma.
    std::int64_t tactical_interval_seconds = 6 * simulation::kSecondsPerHour;
    std::int64_t military_interval_seconds = 12 * simulation::kSecondsPerHour;
    std::int64_t economic_interval_seconds = simulation::kSecondsPerDay;
    std::int64_t diplomatic_interval_seconds = simulation::kSecondsPerDay;
    std::int64_t intel_interval_seconds = simulation::kSecondsPerDay;
    std::int64_t strategic_interval_seconds = 2 * simulation::kSecondsPerDay;

    // Presupuesto configurable por nación y ciclo.
    std::int32_t max_orders_per_military_eval = 4;
    std::int32_t max_recruits_per_econ_eval = 2;
    std::int32_t max_diplomatic_actions_per_eval = 2;
    std::int32_t max_espionage_ops_active_per_nation = 2;

    // Umbrales económicos de sostenibilidad
    std::int64_t min_food_reserve = 120;
    std::int64_t min_money_reserve = 150;
    std::int32_t max_upkeep_to_income_pct = 75;

    // Umbrales militares y diplomáticos
    std::int32_t offensive_power_ratio_pct = 125; // > 1.25x ventaja local estimada
    std::int32_t retreat_power_ratio_pct = 55;    // < 0.55x desventaja
    std::int32_t optimal_stack_target = 22;       // Regla 20/50
    std::int32_t stack_split_threshold = 34;
    std::int64_t diplomacy_cooldown_seconds = 2 * simulation::kSecondsPerDay;
    std::int32_t war_min_readiness_pct = 115;

    // Configuración de espionaje
    std::array<EspionageOpConfig, 4> espionage = {{
        {45, 12 * simulation::kSecondsPerHour, 72, 20}, // Reconocimiento militar
        {55, 18 * simulation::kSecondsPerHour, 65, 25}, // Inteligencia económica
        {40, simulation::kSecondsPerDay,       80, 10}, // Contraespionaje
        {95, simulation::kSecondsPerDay,       45, 42}  // Sabotaje
    }};

    bool enable_personality_drift = true;
    bool respect_fog_of_war = true;
    bool enforce_diplomacy_in_military = true;
};

struct AIDiagnostics {
    std::uint64_t eval_ticks_total = 0;
    std::uint64_t decisions_recorded = 0;
    std::uint64_t campaigns_created = 0;
    std::uint64_t campaigns_cancelled = 0;
    std::uint64_t diplomatic_events = 0;
    std::uint64_t espionage_ops_launched = 0;
    std::uint64_t espionage_ops_succeeded = 0;
    std::uint64_t espionage_ops_detected = 0;
    std::uint64_t amphibious_ops_planned = 0;
    std::uint64_t last_eval_us = 0;
    std::uint64_t ai_checksum = 0;
};

} // namespace engine::ai

#endif // ENGINE_AI_AI_TYPES_HPP
