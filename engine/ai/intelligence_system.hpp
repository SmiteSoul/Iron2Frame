#ifndef ENGINE_AI_INTELLIGENCE_SYSTEM_HPP
#define ENGINE_AI_INTELLIGENCE_SYSTEM_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "engine/ai/ai_types.hpp"
#include "engine/ai/diplomacy_system.hpp"
#include "engine/economy/economy_system.hpp"
#include "engine/military/military_system.hpp"
#include "engine/simulation/simulation_manager.hpp"
#include "engine/world/world_types.hpp"

namespace engine::ai {

/// Vista estrictamente limitada de conocimiento que posee una nación sobre el mundo.
/// Garantiza que la IA y el jugador usen el mismo modelo de niebla de guerra.
struct NationIntelView {
    std::uint8_t nation_id = world::kNoNation;
    std::vector<ProvinceIntel> provinces;
    std::array<ForeignNationIntel, kMaxAINations> nations = {};
    std::vector<ObservedArmyContact> observed_contacts;
    std::int32_t counter_intel_bonus = 0; // 0..60
    simulation::WorldTime last_refresh_time = 0;
};

/// Sistema de inteligencia, espionaje y niebla de guerra.
/// Separa explícitamente el estado real del mundo de lo que cada nación conoce.
class IntelligenceSystem {
public:
    IntelligenceSystem() = default;

    void initialize(
        const world::WorldMap& world,
        simulation::SimulationManager& sim,
        economy::EconomySystem& econ,
        military::MilitarySystem& mil,
        DiplomaticSystem& diplo,
        const AIConfig& config = AIConfig{}) noexcept;

    void reset() noexcept;

    /// Actualiza la visión directa (propias + aliadas + fronteras adyacentes) y decae
    /// la confianza de la información histórica antigua.
    void refresh_nation_intel(std::uint8_t nation_id, simulation::WorldTime now) noexcept;
    void refresh_all_intel(simulation::WorldTime now) noexcept;

    /// Lanza una operación de espionaje real (descuenta dinero vía EconomySystem y
    /// programa su resolución mediante evento discreto en SimulationManager).
    core::Error launch_espionage_op(
        std::uint8_t actor_nation,
        std::uint8_t target_nation,
        std::uint16_t target_province,
        EspionageOpType type,
        std::uint32_t* out_op_id = nullptr) noexcept;

    /// Resuelve el evento discreto de finalización de espionaje.
    void handle_espionage_event(const simulation::SimulationEvent& ev, simulation::WorldTime now) noexcept;

    /// Aplica un informe de reconocimiento directo (útil para pruebas deterministas).
    void inject_recon_report(
        std::uint8_t viewer_nation,
        std::uint16_t target_province,
        std::int32_t confidence_pct = 90) noexcept;

    // --- Consultas de solo lectura (niebla de guerra) ---
    const NationIntelView* nation_view(std::uint8_t nation_id) const noexcept;
    const ProvinceIntel* province_intel(std::uint8_t viewer, std::uint16_t province_id) const noexcept;
    const ForeignNationIntel* foreign_intel(std::uint8_t viewer, std::uint8_t target_nation) const noexcept;
    std::uint32_t active_ops_count(std::uint8_t actor_nation) const noexcept;
    const std::vector<ActiveEspionageOp>& active_ops() const noexcept { return active_ops_; }

    const IntelEventRecord* recent_event(std::size_t reverse_index) const noexcept;
    std::size_t event_count() const noexcept { return log_count_; }

    std::uint64_t ops_launched() const noexcept { return ops_launched_; }
    std::uint64_t ops_succeeded() const noexcept { return ops_succeeded_; }
    std::uint64_t ops_detected() const noexcept { return ops_detected_; }

    std::uint64_t compute_checksum() const noexcept;

private:
    std::int32_t estimate_army_strength_noisy(
        const military::Army& army,
        std::uint8_t viewer,
        std::int32_t confidence_pct) const noexcept;

    void upsert_contact(
        NationIntelView& view,
        const military::Army& army,
        std::int32_t strength_est,
        std::int32_t confidence_pct,
        simulation::WorldTime now) noexcept;

    void record_event(
        simulation::WorldTime now,
        std::uint8_t actor,
        std::uint8_t target,
        EspionageOpType type,
        bool succeeded,
        bool detected,
        const char* fmt,
        ...) noexcept;

    const world::WorldMap* world_ = nullptr;
    simulation::SimulationManager* sim_ = nullptr;
    economy::EconomySystem* econ_ = nullptr;
    military::MilitarySystem* mil_ = nullptr;
    DiplomaticSystem* diplo_ = nullptr;
    AIConfig config_ = {};

    std::vector<NationIntelView> views_;
    std::vector<ActiveEspionageOp> active_ops_;
    std::uint32_t next_op_id_ = 1U;

    std::array<IntelEventRecord, kIntelLogCapacity> log_ = {};
    std::size_t log_head_ = 0;
    std::size_t log_count_ = 0;

    std::uint64_t ops_launched_ = 0;
    std::uint64_t ops_succeeded_ = 0;
    std::uint64_t ops_detected_ = 0;
};

} // namespace engine::ai

#endif // ENGINE_AI_INTELLIGENCE_SYSTEM_HPP
