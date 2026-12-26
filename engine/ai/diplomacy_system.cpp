#include "engine/ai/diplomacy_system.hpp"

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

} // namespace

void DiplomaticSystem::reset() noexcept {
    nation_count_ = 0;
    world_ = nullptr;
    sim_ = nullptr;
    proposals_.clear();
    next_proposal_id_ = 1U;
    log_head_ = 0;
    log_count_ = 0;
    for (std::size_t i = 0; i < kMaxAINations; ++i) {
        popularity_[i] = 60;
        nation_names_[i].clear();
        for (std::size_t j = 0; j < kMaxAINations; ++j) {
            matrix_[i][j] = DiplomaticRelation{};
        }
    }
}

void DiplomaticSystem::initialize(
    const world::WorldMap& world,
    simulation::SimulationManager& sim,
    const AIConfig& config) noexcept {
    reset();
    world_ = &world;
    sim_ = &sim;
    config_ = config;
    nation_count_ = std::min(world.nations.size(), kMaxAINations);

    for (std::size_t i = 0; i < nation_count_; ++i) {
        nation_names_[i] = world.nations[i].name.empty() ? "Nación" : world.nations[i].name;
        popularity_[i] = 62;
    }

    refresh_borders_and_proposals(world, sim.current_time());
}

void DiplomaticSystem::refresh_borders_and_proposals(
    const world::WorldMap& world,
    simulation::WorldTime now) noexcept {
    for (std::size_t i = 0; i < nation_count_; ++i) {
        for (std::size_t j = 0; j < nation_count_; ++j) {
            matrix_[i][j].shared_borders = 0;
        }
    }

    for (const world::Province& p : world.provinces) {
        if (p.nation_id >= nation_count_) continue;
        for (const world::ProvinceNeighbor& nb : p.neighbors) {
            if (nb.province_id >= world.provinces.size()) continue;
            const std::uint8_t other = world.provinces[nb.province_id].nation_id;
            if (other >= nation_count_ || other == p.nation_id) continue;
            matrix_[p.nation_id][other].shared_borders += 1U;
        }
    }

    for (std::size_t i = 0; i < nation_count_; ++i) {
        for (std::size_t j = i + 1U; j < nation_count_; ++j) {
            const std::uint32_t borders = matrix_[i][j].shared_borders;
            const std::int32_t friction = clamp_i32(static_cast<std::int32_t>(borders * 10U), 0, 65);
            matrix_[i][j].border_friction = friction;
            matrix_[j][i].border_friction = friction;
        }
    }

    for (DiplomaticProposal& pr : proposals_) {
        if (pr.active && now >= pr.expires_time) {
            pr.active = false;
        }
    }
    proposals_.erase(
        std::remove_if(proposals_.begin(), proposals_.end(),
                       [](const DiplomaticProposal& pr) { return !pr.active; }),
        proposals_.end());
}

const DiplomaticRelation& DiplomaticSystem::relation(std::uint8_t a, std::uint8_t b) const noexcept {
    static const DiplomaticRelation kSelf{};
    if (!valid_pair(a, b)) return kSelf;
    return matrix_[a][b];
}

DiplomaticRelation& DiplomaticSystem::relation_mut(std::uint8_t a, std::uint8_t b) noexcept {
    return matrix_[a][b];
}

std::int32_t DiplomaticSystem::global_popularity(std::uint8_t nation_id) const noexcept {
    if (nation_id >= nation_count_) return 50;
    return popularity_[nation_id];
}

void DiplomaticSystem::adjust_global_popularity(std::uint8_t nation_id, std::int32_t delta) noexcept {
    if (nation_id >= nation_count_) return;
    popularity_[nation_id] = clamp_i32(popularity_[nation_id] + delta, 0, 100);
}

void DiplomaticSystem::adjust_opinion_and_trust(
    std::uint8_t a,
    std::uint8_t b,
    std::int32_t opinion_delta,
    std::int32_t trust_delta) noexcept {
    if (!valid_pair(a, b)) return;
    DiplomaticRelation& ab = relation_mut(a, b);
    DiplomaticRelation& ba = relation_mut(b, a);
    ab.opinion = clamp_i32(ab.opinion + opinion_delta, -100, 100);
    ba.opinion = clamp_i32(ba.opinion + opinion_delta, -100, 100);
    ab.trust = clamp_i32(ab.trust + trust_delta, 0, 100);
    ba.trust = clamp_i32(ba.trust + trust_delta, 0, 100);
}

bool DiplomaticSystem::is_at_war(std::uint8_t a, std::uint8_t b) const noexcept {
    if (!valid_pair(a, b)) return false;
    return matrix_[a][b].state == DiplomaticState::War;
}

bool DiplomaticSystem::are_allied(std::uint8_t a, std::uint8_t b) const noexcept {
    if (!valid_pair(a, b)) return false;
    return matrix_[a][b].state == DiplomaticState::Alliance;
}

bool DiplomaticSystem::has_non_aggression(std::uint8_t a, std::uint8_t b) const noexcept {
    if (!valid_pair(a, b)) return false;
    const DiplomaticState st = matrix_[a][b].state;
    return st == DiplomaticState::NonAggression ||
           st == DiplomaticState::RightOfPassage ||
           st == DiplomaticState::Alliance;
}

bool DiplomaticSystem::can_transit(std::uint8_t a, std::uint8_t b) const noexcept {
    if (a == b) return true;
    if (!valid_pair(a, b)) return false;
    const DiplomaticState st = matrix_[a][b].state;
    return st == DiplomaticState::War ||
           st == DiplomaticState::RightOfPassage ||
           st == DiplomaticState::Alliance;
}

bool DiplomaticSystem::shares_vision(std::uint8_t a, std::uint8_t b) const noexcept {
    if (a == b) return true;
    if (!valid_pair(a, b)) return false;
    return matrix_[a][b].state == DiplomaticState::Alliance;
}

bool DiplomaticSystem::is_on_cooldown(
    std::uint8_t a,
    std::uint8_t b,
    simulation::WorldTime now) const noexcept {
    if (!valid_pair(a, b)) return true;
    return now < matrix_[a][b].cooldown_until;
}

std::uint32_t DiplomaticSystem::count_active_wars(std::uint8_t nation_id) const noexcept {
    if (nation_id >= nation_count_) return 0U;
    std::uint32_t count = 0U;
    for (std::size_t j = 0; j < nation_count_; ++j) {
        if (j != nation_id && matrix_[nation_id][j].state == DiplomaticState::War) {
            ++count;
        }
    }
    return count;
}

std::uint32_t DiplomaticSystem::count_allies(std::uint8_t nation_id) const noexcept {
    if (nation_id >= nation_count_) return 0U;
    std::uint32_t count = 0U;
    for (std::size_t j = 0; j < nation_count_; ++j) {
        if (j != nation_id && matrix_[nation_id][j].state == DiplomaticState::Alliance) {
            ++count;
        }
    }
    return count;
}

bool DiplomaticSystem::share_common_enemy(std::uint8_t a, std::uint8_t b) const noexcept {
    if (!valid_pair(a, b)) return false;
    for (std::size_t k = 0; k < nation_count_; ++k) {
        if (k == a || k == b) continue;
        if (matrix_[a][k].state == DiplomaticState::War &&
            matrix_[b][k].state == DiplomaticState::War) {
            return true;
        }
    }
    return false;
}

bool DiplomaticSystem::declare_war(
    std::uint8_t aggressor,
    std::uint8_t target,
    bool formal_declaration,
    const char* reason_es) noexcept {
    if (!valid_pair(aggressor, target) || sim_ == nullptr) return false;
    if (matrix_[aggressor][target].state == DiplomaticState::War) return false;

    const simulation::WorldTime now = sim_->current_time();
    const DiplomaticState prev = matrix_[aggressor][target].state;
    const bool broke_treaty = (prev == DiplomaticState::Alliance ||
                               prev == DiplomaticState::RightOfPassage ||
                               prev == DiplomaticState::NonAggression);
    const bool betrayal = broke_treaty || !formal_declaration;

    DiplomaticRelation& ab = relation_mut(aggressor, target);
    DiplomaticRelation& ba = relation_mut(target, aggressor);
    ab.state = DiplomaticState::War;
    ba.state = DiplomaticState::War;
    ab.wars_fought = static_cast<std::uint16_t>(ab.wars_fought + 1U);
    ba.wars_fought = static_cast<std::uint16_t>(ba.wars_fought + 1U);
    ab.last_change_time = now;
    ba.last_change_time = now;
    ab.cooldown_until = now + config_.diplomacy_cooldown_seconds;
    ba.cooldown_until = now + config_.diplomacy_cooldown_seconds;
    ab.last_war_was_surprise = !formal_declaration;
    ba.last_war_was_surprise = !formal_declaration;

    std::int32_t op_pen = -55;
    std::int32_t tr_pen = -25;
    std::int32_t pop_pen = -6;
    if (broke_treaty) {
        ab.treaties_broken = static_cast<std::uint16_t>(ab.treaties_broken + 1U);
        ba.treaties_broken = static_cast<std::uint16_t>(ba.treaties_broken + 1U);
        op_pen -= 25;
        tr_pen -= 35;
        pop_pen -= 18;
    }
    if (!formal_declaration) {
        pop_pen -= 20;
        tr_pen -= 20;
    }
    adjust_opinion_and_trust(aggressor, target, op_pen, tr_pen);
    adjust_global_popularity(aggressor, pop_pen);

    // Otras naciones penalizan traiciones y ataques sorpresa (doctrina diplomática).
    if (betrayal) {
        for (std::size_t k = 0; k < nation_count_; ++k) {
            if (k == aggressor || k == target) continue;
            adjust_opinion_and_trust(aggressor, static_cast<std::uint8_t>(k), -14, -12);
        }
    }

    // Cancelar propuestas pendientes entre ambos países.
    for (DiplomaticProposal& pr : proposals_) {
        if ((pr.from_nation == aggressor && pr.to_nation == target) ||
            (pr.from_nation == target && pr.to_nation == aggressor)) {
            pr.active = false;
        }
    }

    record_event(now, aggressor, target, DiplomaticState::War, betrayal,
                 "%s declara la guerra %s a %s (%s)",
                 nation_names_[aggressor].c_str(),
                 formal_declaration ? "formal" : "sorpresa",
                 nation_names_[target].c_str(),
                 (reason_es && reason_es[0]) ? reason_es : "intereses estratégicos");
    return true;
}

bool DiplomaticSystem::propose_agreement(
    std::uint8_t from,
    std::uint8_t to,
    DiplomaticProposalKind kind,
    const char* reason_es,
    std::uint32_t* out_proposal_id) noexcept {
    if (!valid_pair(from, to) || sim_ == nullptr) return false;
    const simulation::WorldTime now = sim_->current_time();

    // Evitar duplicados pendientes del mismo par.
    for (const DiplomaticProposal& existing : proposals_) {
        if (existing.active && existing.from_nation == from &&
            existing.to_nation == to && existing.kind == kind) {
            if (out_proposal_id) *out_proposal_id = existing.proposal_id;
            return true;
        }
    }

    DiplomaticProposal pr;
    pr.proposal_id = next_proposal_id_++;
    pr.from_nation = from;
    pr.to_nation = to;
    pr.kind = kind;
    pr.created_time = now;
    pr.expires_time = now + 3 * simulation::kSecondsPerDay;
    pr.active = true;
    std::snprintf(pr.reason, sizeof(pr.reason), "%s",
                  (reason_es && reason_es[0]) ? reason_es : "interés mutuo");
    proposals_.push_back(pr);
    if (out_proposal_id) *out_proposal_id = pr.proposal_id;
    return true;
}

bool DiplomaticSystem::accept_proposal(std::uint32_t proposal_id, const char* note_es) noexcept {
    if (sim_ == nullptr) return false;
    const simulation::WorldTime now = sim_->current_time();
    for (DiplomaticProposal& pr : proposals_) {
        if (!pr.active || pr.proposal_id != proposal_id) continue;
        pr.active = false;
        const std::uint8_t a = pr.from_nation;
        const std::uint8_t b = pr.to_nation;
        if (!valid_pair(a, b)) return false;

        DiplomaticState new_state = DiplomaticState::Neutral;
        std::int32_t op_gain = 10;
        std::int32_t tr_gain = 8;
        switch (pr.kind) {
            case DiplomaticProposalKind::Peace:
                new_state = DiplomaticState::Neutral;
                op_gain = 22;
                tr_gain = 10;
                break;
            case DiplomaticProposalKind::Ceasefire:
                new_state = DiplomaticState::Ceasefire;
                op_gain = 12;
                tr_gain = 6;
                break;
            case DiplomaticProposalKind::NonAggression:
                new_state = DiplomaticState::NonAggression;
                op_gain = 16;
                tr_gain = 12;
                break;
            case DiplomaticProposalKind::RightOfPassage:
                new_state = DiplomaticState::RightOfPassage;
                op_gain = 20;
                tr_gain = 14;
                break;
            case DiplomaticProposalKind::Alliance:
                new_state = DiplomaticState::Alliance;
                op_gain = 28;
                tr_gain = 20;
                break;
        }

        DiplomaticRelation& ab = relation_mut(a, b);
        DiplomaticRelation& ba = relation_mut(b, a);
        ab.state = new_state;
        ba.state = new_state;
        ab.treaties_honored = static_cast<std::uint16_t>(ab.treaties_honored + 1U);
        ba.treaties_honored = static_cast<std::uint16_t>(ba.treaties_honored + 1U);
        ab.last_change_time = now;
        ba.last_change_time = now;
        ab.cooldown_until = now + config_.diplomacy_cooldown_seconds;
        ba.cooldown_until = now + config_.diplomacy_cooldown_seconds;
        adjust_opinion_and_trust(a, b, op_gain, tr_gain);
        adjust_global_popularity(a, 3);
        adjust_global_popularity(b, 3);

        record_event(now, a, b, new_state, false,
                     "%s y %s firman %s (%s)",
                     nation_names_[a].c_str(),
                     nation_names_[b].c_str(),
                     proposal_kind_es(pr.kind),
                     (note_es && note_es[0]) ? note_es : pr.reason);
        return true;
    }
    return false;
}

bool DiplomaticSystem::reject_proposal(std::uint32_t proposal_id, const char* note_es) noexcept {
    if (sim_ == nullptr) return false;
    const simulation::WorldTime now = sim_->current_time();
    for (DiplomaticProposal& pr : proposals_) {
        if (!pr.active || pr.proposal_id != proposal_id) continue;
        pr.active = false;
        adjust_opinion_and_trust(pr.from_nation, pr.to_nation, -5, -2);
        record_event(now, pr.to_nation, pr.from_nation, relation(pr.from_nation, pr.to_nation).state, false,
                     "%s rechaza %s de %s (%s)",
                     nation_names_[pr.to_nation].c_str(),
                     proposal_kind_es(pr.kind),
                     nation_names_[pr.from_nation].c_str(),
                     (note_es && note_es[0]) ? note_es : "condiciones desfavorables");
        return true;
    }
    return false;
}

bool DiplomaticSystem::break_treaty(
    std::uint8_t breaker,
    std::uint8_t partner,
    const char* reason_es) noexcept {
    if (!valid_pair(breaker, partner) || sim_ == nullptr) return false;
    const simulation::WorldTime now = sim_->current_time();
    const DiplomaticState prev = matrix_[breaker][partner].state;
    if (prev == DiplomaticState::Neutral || prev == DiplomaticState::War) return false;

    DiplomaticRelation& ab = relation_mut(breaker, partner);
    DiplomaticRelation& ba = relation_mut(partner, breaker);
    ab.state = DiplomaticState::Neutral;
    ba.state = DiplomaticState::Neutral;
    ab.treaties_broken = static_cast<std::uint16_t>(ab.treaties_broken + 1U);
    ba.treaties_broken = static_cast<std::uint16_t>(ba.treaties_broken + 1U);
    ab.last_change_time = now;
    ba.last_change_time = now;
    ab.cooldown_until = now + config_.diplomacy_cooldown_seconds;
    ba.cooldown_until = now + config_.diplomacy_cooldown_seconds;
    adjust_opinion_and_trust(breaker, partner, -30, -30);
    adjust_global_popularity(breaker, -12);

    record_event(now, breaker, partner, DiplomaticState::Neutral, true,
                 "%s rompe %s con %s (%s)",
                 nation_names_[breaker].c_str(),
                 diplomatic_state_es(prev),
                 nation_names_[partner].c_str(),
                 (reason_es && reason_es[0]) ? reason_es : "cambio estratégico");
    return true;
}

bool DiplomaticSystem::set_relation_direct(
    std::uint8_t a,
    std::uint8_t b,
    DiplomaticState state,
    std::int32_t opinion,
    std::int32_t trust) noexcept {
    if (!valid_pair(a, b)) return false;
    const simulation::WorldTime now = (sim_ != nullptr) ? sim_->current_time() : 0;
    DiplomaticRelation& ab = relation_mut(a, b);
    DiplomaticRelation& ba = relation_mut(b, a);
    ab.state = state;
    ba.state = state;
    ab.opinion = clamp_i32(opinion, -100, 100);
    ba.opinion = clamp_i32(opinion, -100, 100);
    ab.trust = clamp_i32(trust, 0, 100);
    ba.trust = clamp_i32(trust, 0, 100);
    ab.last_change_time = now;
    ba.last_change_time = now;
    return true;
}

std::vector<DiplomaticProposal> DiplomaticSystem::pending_proposals_for(std::uint8_t nation_id) const {
    std::vector<DiplomaticProposal> out;
    for (const DiplomaticProposal& pr : proposals_) {
        if (pr.active && pr.to_nation == nation_id) {
            out.push_back(pr);
        }
    }
    return out;
}

const DiplomaticEventRecord* DiplomaticSystem::recent_event(std::size_t reverse_index) const noexcept {
    if (reverse_index >= log_count_) return nullptr;
    const std::size_t idx =
        (log_head_ + kDiplomaticLogCapacity - 1U - reverse_index) % kDiplomaticLogCapacity;
    return &log_[idx];
}

void DiplomaticSystem::record_event(
    simulation::WorldTime now,
    std::uint8_t a,
    std::uint8_t b,
    DiplomaticState new_state,
    bool betrayal,
    const char* fmt,
    ...) noexcept {
    DiplomaticEventRecord& rec = log_[log_head_];
    rec = DiplomaticEventRecord{};
    rec.world_time = now;
    rec.nation_a = a;
    rec.nation_b = b;
    rec.new_state = new_state;
    rec.is_betrayal = betrayal;

    va_list args;
    va_start(args, fmt);
    std::vsnprintf(rec.summary, sizeof(rec.summary), fmt, args);
    va_end(args);

    log_head_ = (log_head_ + 1U) % kDiplomaticLogCapacity;
    if (log_count_ < kDiplomaticLogCapacity) {
        ++log_count_;
    }
}

bool DiplomaticSystem::hostility_predicate(void* ctx, std::uint8_t a, std::uint8_t b) noexcept {
    if (ctx == nullptr) return a != b;
    const auto* self = static_cast<const DiplomaticSystem*>(ctx);
    return self->is_at_war(a, b);
}

bool DiplomaticSystem::transit_predicate(void* ctx, std::uint8_t a, std::uint8_t b) noexcept {
    if (ctx == nullptr) return true;
    const auto* self = static_cast<const DiplomaticSystem*>(ctx);
    return self->can_transit(a, b);
}

void DiplomaticSystem::neutral_trespass_callback(
    void* ctx,
    std::uint8_t aggressor,
    std::uint8_t victim,
    std::uint16_t /*province_id*/) noexcept {
    if (ctx == nullptr) return;
    auto* self = static_cast<DiplomaticSystem*>(ctx);
    if (!self->is_at_war(aggressor, victim) && !self->can_transit(aggressor, victim)) {
        self->declare_war(aggressor, victim, false, "invasión fronteriza sin permiso de paso");
    }
}

std::uint64_t DiplomaticSystem::compute_checksum() const noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    auto mix = [&](std::uint64_t v) {
        h ^= v;
        h *= 1099511628211ULL;
    };
    mix(nation_count_);
    for (std::size_t i = 0; i < nation_count_; ++i) {
        mix(static_cast<std::uint64_t>(popularity_[i]));
        for (std::size_t j = i + 1U; j < nation_count_; ++j) {
            mix(static_cast<std::uint64_t>(matrix_[i][j].state));
            mix(static_cast<std::uint64_t>(static_cast<std::uint32_t>(matrix_[i][j].opinion)));
            mix(static_cast<std::uint64_t>(matrix_[i][j].trust));
            mix(matrix_[i][j].treaties_broken);
        }
    }
    return h;
}

} // namespace engine::ai
