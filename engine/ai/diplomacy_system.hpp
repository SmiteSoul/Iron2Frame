#ifndef ENGINE_AI_DIPLOMACY_SYSTEM_HPP
#define ENGINE_AI_DIPLOMACY_SYSTEM_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "engine/ai/ai_types.hpp"
#include "engine/simulation/simulation_manager.hpp"
#include "engine/world/world_types.hpp"

namespace engine::ai {

/// Sistema diplomático determinista con relaciones bilaterales, popularidad global,
/// propuestas pendientes, enfriamientos anti-oscilación y consecuencias persistentes.
class DiplomaticSystem {
public:
    DiplomaticSystem() = default;

    void initialize(
        const world::WorldMap& world,
        simulation::SimulationManager& sim,
        const AIConfig& config = AIConfig{}) noexcept;

    void reset() noexcept;

    /// Actualiza fricción fronteriza y expira propuestas vencidas.
    void refresh_borders_and_proposals(const world::WorldMap& world, simulation::WorldTime now) noexcept;

    // --- Consultas de estado ---
    std::size_t nation_count() const noexcept { return nation_count_; }
    const DiplomaticRelation& relation(std::uint8_t a, std::uint8_t b) const noexcept;
    std::int32_t global_popularity(std::uint8_t nation_id) const noexcept;
    void adjust_global_popularity(std::uint8_t nation_id, std::int32_t delta) noexcept;
    void adjust_opinion_and_trust(
        std::uint8_t a,
        std::uint8_t b,
        std::int32_t opinion_delta,
        std::int32_t trust_delta) noexcept;

    bool is_at_war(std::uint8_t a, std::uint8_t b) const noexcept;
    bool are_allied(std::uint8_t a, std::uint8_t b) const noexcept;
    bool has_non_aggression(std::uint8_t a, std::uint8_t b) const noexcept;
    bool can_transit(std::uint8_t a, std::uint8_t b) const noexcept;
    bool shares_vision(std::uint8_t a, std::uint8_t b) const noexcept;
    bool is_on_cooldown(std::uint8_t a, std::uint8_t b, simulation::WorldTime now) const noexcept;
    std::uint32_t count_active_wars(std::uint8_t nation_id) const noexcept;
    std::uint32_t count_allies(std::uint8_t nation_id) const noexcept;
    bool share_common_enemy(std::uint8_t a, std::uint8_t b) const noexcept;

    // --- Acciones diplomáticas con consecuencias persistentes ---
    bool declare_war(
        std::uint8_t aggressor,
        std::uint8_t target,
        bool formal_declaration,
        const char* reason_es = nullptr) noexcept;

    bool propose_agreement(
        std::uint8_t from,
        std::uint8_t to,
        DiplomaticProposalKind kind,
        const char* reason_es = nullptr,
        std::uint32_t* out_proposal_id = nullptr) noexcept;

    bool accept_proposal(std::uint32_t proposal_id, const char* note_es = nullptr) noexcept;
    bool reject_proposal(std::uint32_t proposal_id, const char* note_es = nullptr) noexcept;

    bool break_treaty(
        std::uint8_t breaker,
        std::uint8_t partner,
        const char* reason_es = nullptr) noexcept;

    /// Fuerza estado diplomático directo (para escenarios reproducibles de prueba).
    bool set_relation_direct(
        std::uint8_t a,
        std::uint8_t b,
        DiplomaticState state,
        std::int32_t opinion,
        std::int32_t trust) noexcept;

    // --- Propuestas e historial ---
    const std::vector<DiplomaticProposal>& proposals() const noexcept { return proposals_; }
    std::vector<DiplomaticProposal> pending_proposals_for(std::uint8_t nation_id) const;

    const DiplomaticEventRecord* recent_event(std::size_t reverse_index) const noexcept;
    std::size_t event_count() const noexcept { return log_count_; }

    /// Predicado estático compatible con `MilitarySystem::set_hostility_predicate`.
    static bool hostility_predicate(void* ctx, std::uint8_t a, std::uint8_t b) noexcept;
    /// Predicado estático compatible con `MilitarySystem::set_transit_predicate`.
    static bool transit_predicate(void* ctx, std::uint8_t a, std::uint8_t b) noexcept;
    /// Callback estático compatible con `MilitarySystem::set_neutral_trespass_callback`.
    static void neutral_trespass_callback(
        void* ctx,
        std::uint8_t aggressor,
        std::uint8_t victim,
        std::uint16_t province_id) noexcept;

    std::uint64_t compute_checksum() const noexcept;

private:
    bool valid_pair(std::uint8_t a, std::uint8_t b) const noexcept {
        return a < nation_count_ && b < nation_count_ && a != b;
    }
    DiplomaticRelation& relation_mut(std::uint8_t a, std::uint8_t b) noexcept;
    void record_event(
        simulation::WorldTime now,
        std::uint8_t a,
        std::uint8_t b,
        DiplomaticState new_state,
        bool betrayal,
        const char* fmt,
        ...) noexcept;

    std::size_t nation_count_ = 0;
    const world::WorldMap* world_ = nullptr;
    simulation::SimulationManager* sim_ = nullptr;
    AIConfig config_ = {};

    std::array<std::array<DiplomaticRelation, kMaxAINations>, kMaxAINations> matrix_ = {};
    std::array<std::int32_t, kMaxAINations> popularity_ = {};
    std::array<std::string, kMaxAINations> nation_names_;
    std::vector<DiplomaticProposal> proposals_;
    std::uint32_t next_proposal_id_ = 1U;

    std::array<DiplomaticEventRecord, kDiplomaticLogCapacity> log_ = {};
    std::size_t log_head_ = 0;
    std::size_t log_count_ = 0;
};

} // namespace engine::ai

#endif // ENGINE_AI_DIPLOMACY_SYSTEM_HPP
