#ifndef ENGINE_AI_AI_COMPONENTS_HPP
#define ENGINE_AI_AI_COMPONENTS_HPP

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "engine/ai/ai_types.hpp"
#include "engine/ai/diplomacy_system.hpp"
#include "engine/ai/doctrine_manager.hpp"
#include "engine/ai/intelligence_system.hpp"
#include "engine/economy/economy_system.hpp"
#include "engine/military/military_system.hpp"
#include "engine/simulation/simulation_manager.hpp"
#include "engine/world/world_types.hpp"

namespace engine::ai {

/// Contexto compartido de solo lectura/acción proporcionado a los submódulos de una NationAI.
struct AIContext {
    std::uint8_t nation_id = world::kNoNation;
    const world::WorldMap* world = nullptr;
    simulation::SimulationManager* sim = nullptr;
    economy::EconomySystem* econ = nullptr;
    military::MilitarySystem* mil = nullptr;
    DiplomaticSystem* diplo = nullptr;
    IntelligenceSystem* intel = nullptr;
    const DoctrineManager* doctrine = nullptr;
    const AIConfig* config = nullptr;
    simulation::WorldTime now = 0;

    const char* nation_name(std::uint8_t nid) const noexcept;
    const char* province_name(std::uint16_t pid) const noexcept;
    std::uint16_t capital_province(std::uint8_t nid) const noexcept;
    std::int32_t own_total_strength() const noexcept;
    std::int32_t own_province_count() const noexcept;
};

/// Gestiona la personalidad estratégica de una nación y su evolución moderada.
class PersonalitySystem {
public:
    void set_profile(PersonalityType type) noexcept;
    PersonalityType profile() const noexcept { return type_; }
    const PersonalityWeights& weights() const noexcept { return weights_; }

    /// Ajusta moderadamente los pesos según la situación sin giros bruscos.
    void evolve(const EconomicPlan& econ_plan, const ThreatReport& threats, bool allow_drift) noexcept;

    static PersonalityWeights base_weights_for(PersonalityType type) noexcept;

private:
    PersonalityType type_ = PersonalityType::Balanced;
    PersonalityWeights weights_ = {};
};

/// Evalúa amenazas fronterizas, dos frentes y peligro sobre la capital usando
/// estrictamente la vista de inteligencia de la nación (sin hacer trampas).
class ThreatAssessment {
public:
    ThreatReport evaluate(const AIContext& ctx) const;
    const ThreatReport& last_report() const noexcept { return last_report_; }

private:
    mutable ThreatReport last_report_ = {};
};

/// Administra objetivos estratégicos con creación, priorización, cumplimiento y abandono.
class GoalManager {
public:
    void reset() noexcept {
        goals_.clear();
        next_goal_id_ = 1U;
    }

    void update_goals(
        const AIContext& ctx,
        const PersonalityWeights& weights,
        const EconomicPlan& econ_plan,
        const ThreatReport& threats,
        const DoctrineManager& doctrine);

    const std::vector<StrategicGoal>& goals() const noexcept { return goals_; }
    const StrategicGoal* primary_goal() const noexcept;

private:
    void upsert_goal(
        GoalType type,
        std::int32_t score,
        std::uint8_t target_nation,
        std::uint16_t target_province,
        economy::ResourceId res,
        simulation::WorldTime now,
        const char* reason_es);

    std::vector<StrategicGoal> goals_;
    std::uint32_t next_goal_id_ = 1U;
};

/// Motor de puntuación de alternativas con desglose de factores, doctrina y explicación legible.
class DecisionEngine {
public:
    void reset() noexcept {
        log_head_ = 0;
        log_count_ = 0;
    }

    /// Evalúa las opciones candidatas, elige la de mayor puntuación y registra el motivo.
    int choose_best(
        std::uint8_t nation_id,
        simulation::WorldTime now,
        const std::vector<DecisionOption>& options,
        const char* error_note = nullptr) noexcept;

    void record_direct(
        std::uint8_t nation_id,
        simulation::WorldTime now,
        const char* category,
        std::int32_t score,
        std::int32_t alternatives,
        const char* doctrine_ref,
        const char* summary,
        const char* error_note = nullptr) noexcept;

    const AIDecisionRecord* recent(std::size_t reverse_index) const noexcept;
    std::size_t count() const noexcept { return log_count_; }

private:
    std::array<AIDecisionRecord, kDecisionLogCapacity> log_ = {};
    std::size_t log_head_ = 0;
    std::size_t log_count_ = 0;
};

/// Planificador de campañas militares (defensa, ofensiva, concentración, reserva y anfibias).
class StrategicPlanner {
public:
    void reset() noexcept {
        campaigns_.clear();
        next_campaign_id_ = 1U;
        campaigns_created_ = 0;
        campaigns_cancelled_ = 0;
    }

    Campaign* create_or_update_campaign(
        CampaignKind kind,
        std::uint8_t target_nation,
        std::uint16_t target_province,
        std::uint16_t staging_province,
        std::int32_t required_strength,
        std::int32_t estimated_risk_pct,
        bool is_amphibious,
        simulation::WorldTime now,
        const char* start_cond,
        const char* cancel_cond,
        const char* risk_summary);

    void prune_and_validate(const AIContext& ctx, std::int32_t& out_cancelled_count);

    std::vector<Campaign>& campaigns_mut() noexcept { return campaigns_; }
    const std::vector<Campaign>& campaigns() const noexcept { return campaigns_; }
    std::uint32_t active_count() const noexcept;
    std::int32_t campaigns_created() const noexcept { return campaigns_created_; }
    std::int32_t campaigns_cancelled() const noexcept { return campaigns_cancelled_; }

private:
    std::vector<Campaign> campaigns_;
    std::uint32_t next_campaign_id_ = 1U;
    std::int32_t campaigns_created_ = 0;
    std::int32_t campaigns_cancelled_ = 0;
};

/// IA económica: evalúa saldos, escasez, mantenimiento y sostenibilidad antes de reclutar.
class EconomicAI {
public:
    EconomicPlan analyze(const AIContext& ctx) const;

    void execute(
        const AIContext& ctx,
        const PersonalityWeights& weights,
        const EconomicPlan& plan,
        const ThreatReport& threats,
        DecisionEngine& decisions,
        std::int32_t& out_recruited,
        std::int32_t& out_errors);

    const EconomicPlan& last_plan() const noexcept { return last_plan_; }

private:
    military::UnitType pick_unit_type(
        const AIContext& ctx,
        const PersonalityWeights& weights,
        const ThreatReport& threats,
        std::uint16_t province_id) const noexcept;

    mutable EconomicPlan last_plan_ = {};
};

/// IA logística y de operaciones anfibias usando obligatoriamente `MilitarySystem::naval_graph()`.
class LogisticsAI {
public:
    /// Busca una invasión anfibia viable sobre islas o costas hostiles separadas por mar.
    bool plan_and_execute_amphibious(
        const AIContext& ctx,
        const ThreatReport& threats,
        StrategicPlanner& planner,
        DecisionEngine& decisions,
        std::int32_t& out_amphibious_planned);

    /// Evalúa si existe suficiente capacidad de transporte y ruta naval segura.
    bool validate_naval_crossing(
        const AIContext& ctx,
        std::uint32_t fleet_id,
        std::uint16_t dest_province,
        std::int32_t army_cargo_weight,
        std::vector<std::uint32_t>& out_route,
        std::int32_t& out_risk_pct) const noexcept;
};

/// IA táctica: retiradas, fusión/división de pilas (regla 20/50) y apoyo a distancia.
class TacticalAI {
public:
    void execute(
        const AIContext& ctx,
        const ThreatReport& threats,
        DecisionEngine& decisions,
        std::int32_t& out_retreats,
        std::int32_t& out_errors);
};

/// IA militar estratégica: guarniciones, reservas, ofensivas y defensa de múltiples frentes.
class MilitaryAI {
public:
    void execute(
        const AIContext& ctx,
        const PersonalityWeights& weights,
        const EconomicPlan& econ_plan,
        const ThreatReport& threats,
        StrategicPlanner& planner,
        LogisticsAI& logistics,
        DecisionEngine& decisions,
        std::int32_t& out_amph_planned,
        std::int32_t& out_errors);

    /// Selecciona la provincia propia con mayor valor estratégico para defensa.
    std::uint16_t find_key_defense_province(const AIContext& ctx, const ThreatReport& threats) const noexcept;
};

/// IA diplomática: propuestas, respuestas, pactos de no agresión, alianzas, paz y guerra formal.
class DiplomaticAI {
public:
    void execute(
        const AIContext& ctx,
        const PersonalityWeights& weights,
        const EconomicPlan& econ_plan,
        const ThreatReport& threats,
        DecisionEngine& decisions,
        std::int32_t& out_actions);
};

/// IA de inteligencia y espionaje: reconocimiento, intel económica, contraespionaje y sabotaje.
class IntelligenceAI {
public:
    void execute(
        const AIContext& ctx,
        const PersonalityWeights& weights,
        const EconomicPlan& econ_plan,
        const ThreatReport& threats,
        DecisionEngine& decisions,
        std::int32_t& out_ops);
};

/// Orquestador estratégico de alto nivel por nación.
class StrategicAI {
public:
    void evaluate(
        const AIContext& ctx,
        PersonalitySystem& personality,
        GoalManager& goals,
        ThreatAssessment& threats,
        EconomicAI& econ_ai,
        StrategicPlanner& planner,
        DecisionEngine& decisions);
};

} // namespace engine::ai

#endif // ENGINE_AI_AI_COMPONENTS_HPP
