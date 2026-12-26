#include "engine/ai/ai_components.hpp"

#include <algorithm>
#include <cstdio>

namespace engine::ai {

namespace {

std::int32_t clamp_i32(std::int32_t v, std::int32_t lo, std::int32_t hi) noexcept {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

std::int32_t army_power(const military::MilitarySystem& mil, const military::Army& army, bool atk) noexcept {
    const auto br = mil.evaluate_army_strength(army.id, atk, army.location_province);
    return std::max(1, atk ? br.effective_attack : br.effective_defense);
}

DoctrineEvalContext build_doctrine_ctx(
    const AIContext& ctx,
    const EconomicPlan& econ_plan,
    const ThreatReport& threats,
    bool has_superiority,
    bool oversized_stack = false,
    bool amphibious_ready = false,
    bool target_escort_threat = false,
    bool surprise = false) noexcept {
    DoctrineEvalContext dc;
    dc.economic_crisis = econ_plan.in_crisis || econ_plan.deficit_money;
    dc.food_shortage = econ_plan.deficit_food;
    dc.energy_shortage = econ_plan.deficit_coal || econ_plan.deficit_oil;
    dc.at_war = threats.active_war_fronts > 0;
    dc.multi_front = threats.two_front_risk || threats.active_war_fronts >= 2;
    dc.has_reserves = threats.own_total_strength >= 25;
    dc.has_superiority = has_superiority;
    dc.outnumbered = threats.known_enemy_total_strength > 0 && threats.power_ratio_pct < 85;
    dc.capital_threatened = threats.capital_in_danger;
    dc.amphibious_ready = amphibious_ready;
    dc.target_has_escort_threat = target_escort_threat;
    dc.low_popularity = (ctx.diplo != nullptr && ctx.diplo->global_popularity(ctx.nation_id) < 35);
    dc.oversized_stack = oversized_stack;
    dc.surprise_attack = surprise;
    dc.flanking_exposed = threats.borders.size() >= 3U;
    return dc;
}

} // namespace

// ============================================================================
// AIContext
// ============================================================================

const char* AIContext::nation_name(std::uint8_t nid) const noexcept {
    if (world == nullptr || nid >= world->nations.size()) return "Desconocida";
    return world->nations[nid].name.empty() ? "Nación" : world->nations[nid].name.c_str();
}

const char* AIContext::province_name(std::uint16_t pid) const noexcept {
    if (world == nullptr || pid >= world->provinces.size()) return "Alta mar";
    return world->provinces[pid].name.empty() ? "Provincia" : world->provinces[pid].name.c_str();
}

std::uint16_t AIContext::capital_province(std::uint8_t nid) const noexcept {
    if (world == nullptr || nid >= world->nations.size()) return world::kNoProvince;
    const std::uint16_t anchor = world->nations[nid].anchor_province_id;
    if (anchor < world->provinces.size() && world->provinces[anchor].nation_id == nid) {
        return anchor;
    }
    for (const world::Province& p : world->provinces) {
        if (p.nation_id == nid) return p.id;
    }
    return world::kNoProvince;
}

std::int32_t AIContext::own_total_strength() const noexcept {
    if (mil == nullptr) return 0;
    std::int32_t total = 0;
    for (const military::Army& a : mil->armies()) {
        if (a.is_alive() && a.owner_nation == nation_id) {
            total += army_power(*mil, a, false);
        }
    }
    return total;
}

std::int32_t AIContext::own_province_count() const noexcept {
    if (world == nullptr) return 0;
    std::int32_t count = 0;
    for (const world::Province& p : world->provinces) {
        if (p.nation_id == nation_id) ++count;
    }
    return count;
}

// ============================================================================
// PersonalitySystem
// ============================================================================

PersonalityWeights PersonalitySystem::base_weights_for(PersonalityType type) noexcept {
    PersonalityWeights w;
    switch (type) {
        case PersonalityType::Expansionist:
            w = {155, 85, 95, 125, 85, 130, 100, 125};
            break;
        case PersonalityType::Defensive:
            w = {60, 165, 110, 105, 125, 70, 115, 65};
            break;
        case PersonalityType::Industrial:
            w = {80, 115, 165, 85, 115, 85, 105, 75};
            break;
        case PersonalityType::Militarist:
            w = {130, 105, 80, 165, 75, 115, 110, 135};
            break;
        case PersonalityType::Diplomatic:
            w = {70, 110, 115, 80, 165, 85, 120, 70};
            break;
        case PersonalityType::Opportunist:
            w = {135, 90, 100, 110, 95, 165, 145, 130};
            break;
        case PersonalityType::Balanced:
        default:
            w = {100, 105, 110, 105, 110, 100, 105, 95};
            break;
    }
    return w;
}

void PersonalitySystem::set_profile(PersonalityType type) noexcept {
    type_ = type;
    weights_ = base_weights_for(type);
}

void PersonalitySystem::evolve(
    const EconomicPlan& econ_plan,
    const ThreatReport& threats,
    bool allow_drift) noexcept {
    if (!allow_drift) return;
    const PersonalityWeights base = base_weights_for(type_);
    auto drift = [](std::int32_t cur, std::int32_t target, std::int32_t base_v) noexcept {
        const std::int32_t step = (target > cur) ? 2 : ((target < cur) ? -2 : 0);
        return clamp_i32(cur + step, std::max(40, base_v - 35), std::min(190, base_v + 35));
    };

    const std::int32_t target_def = (threats.power_ratio_pct < 80 || threats.capital_in_danger) ? base.defense + 30 : base.defense;
    const std::int32_t target_eco = econ_plan.in_crisis ? base.economy + 30 : base.economy;
    const std::int32_t target_exp = econ_plan.in_crisis ? std::max(45, base.expansion - 25) : base.expansion;
    const std::int32_t target_dip = threats.two_front_risk ? base.diplomacy + 28 : base.diplomacy;

    weights_.defense = drift(weights_.defense, target_def, base.defense);
    weights_.economy = drift(weights_.economy, target_eco, base.economy);
    weights_.expansion = drift(weights_.expansion, target_exp, base.expansion);
    weights_.diplomacy = drift(weights_.diplomacy, target_dip, base.diplomacy);
}

// ============================================================================
// ThreatAssessment (estrictamente basado en niebla de guerra)
// ============================================================================

ThreatReport ThreatAssessment::evaluate(const AIContext& ctx) const {
    ThreatReport report;
    if (ctx.world == nullptr || ctx.mil == nullptr || ctx.diplo == nullptr || ctx.intel == nullptr) {
        last_report_ = report;
        return report;
    }

    const NationIntelView* view = ctx.intel->nation_view(ctx.nation_id);
    if (view == nullptr) {
        last_report_ = report;
        return report;
    }

    const std::uint16_t capital = ctx.capital_province(ctx.nation_id);
    report.own_total_strength = ctx.own_total_strength();
    report.active_war_fronts = static_cast<std::int32_t>(ctx.diplo->count_active_wars(ctx.nation_id));

    std::int32_t highest_rival_score = 0;
    std::int32_t highest_border_score = 0;
    std::array<bool, kMaxAINations> threatening_nations = {};

    // Fuerza enemiga conocida (jamás consulta ejércitos ocultos directamente).
    for (std::size_t nid = 0; nid < ctx.world->nations.size() && nid < kMaxAINations; ++nid) {
        if (nid == ctx.nation_id) continue;
        const auto other = static_cast<std::uint8_t>(nid);
        const ForeignNationIntel& fi = view->nations[nid];
        const auto& rel = ctx.diplo->relation(ctx.nation_id, other);
        const bool is_war = (rel.state == DiplomaticState::War);
        const bool is_hostile = is_war || rel.opinion < -15 || fi.war_prep_score >= 30;
        if (is_war || (is_hostile && rel.shared_borders > 0)) {
            report.known_enemy_total_strength += fi.estimated_total_strength;
            const std::int32_t rival_score =
                fi.estimated_total_strength + (is_war ? 120 : 0) + (rel.shared_borders > 0 ? 40 : 0) - rel.opinion;
            if (rival_score > highest_rival_score) {
                highest_rival_score = rival_score;
                report.primary_rival = other;
            }
        }
    }

    // Evaluar provincias fronterizas y costeras propias.
    for (const world::Province& p : ctx.world->provinces) {
        if (p.nation_id != ctx.nation_id) continue;
        std::int32_t own_garrison = 0;
        for (const military::Army& a : ctx.mil->armies()) {
            if (a.is_alive() && a.owner_nation == ctx.nation_id && a.location_province == p.id) {
                own_garrison += army_power(*ctx.mil, a, false);
            }
        }

        for (const world::ProvinceNeighbor& nb : p.neighbors) {
            if (nb.province_id >= ctx.world->provinces.size()) continue;
            const world::Province& np = ctx.world->provinces[nb.province_id];
            if (np.nation_id == ctx.nation_id || np.nation_id >= kMaxAINations) continue;
            if (ctx.diplo->are_allied(ctx.nation_id, np.nation_id)) continue;

            const ProvinceIntel& pi = view->provinces[np.id];
            const auto& rel = ctx.diplo->relation(ctx.nation_id, np.nation_id);
            const bool is_war = (rel.state == DiplomaticState::War);
            const bool observed = (pi.level != KnowledgeLevel::Unknown && pi.confidence_pct > 0);
            const std::int32_t enemy_str = observed ? pi.estimated_strength : 0;

            std::int32_t score = is_war ? 45 : 12;
            score += (rel.opinion < 0) ? (-rel.opinion / 4) : 0;
            if (enemy_str > own_garrison) {
                score += clamp_i32((enemy_str - own_garrison) / 3, 0, 40);
            }
            if (p.id == capital) {
                score += 20;
                if ((is_war && (enemy_str * 2 >= own_garrison || own_garrison < 12)) ||
                    enemy_str > own_garrison) {
                    report.capital_in_danger = true;
                }
            }
            score = clamp_i32(score, 0, 100);

            if (is_war || score >= 48) {
                threatening_nations[np.nation_id] = true;
            }

            BorderThreat bt;
            bt.own_province = p.id;
            bt.enemy_province = np.id;
            bt.enemy_nation = np.nation_id;
            bt.known_enemy_strength = enemy_str;
            bt.own_garrison_strength = own_garrison;
            bt.threat_score = score;
            bt.is_coastal = p.is_coastal;
            bt.is_capital_adjacent = (p.id == capital);
            bt.enemy_observed = observed;
            report.borders.push_back(bt);

            if (score > highest_border_score) {
                highest_border_score = score;
                report.most_threatened_province = p.id;
            }
        }

        // Detección de amenaza costera de desembarco
        if (p.is_coastal && p.id == capital && own_garrison < 10 && report.active_war_fronts > 0) {
            report.coastal_landing_threat = true;
        }
    }

    // Comprobar si hay flotas enemigas observadas cerca de nuestras costas
    for (const ObservedArmyContact& c : view->observed_contacts) {
        if (c.domain == military::UnitDomain::Naval &&
            ctx.diplo->is_at_war(ctx.nation_id, c.owner_nation) &&
            c.confidence_pct >= 40) {
            report.coastal_landing_threat = true;
            break;
        }
    }

    std::int32_t front_nations = 0;
    for (bool f : threatening_nations) {
        if (f) ++front_nations;
    }
    report.two_front_risk = (front_nations >= 2) || (report.active_war_fronts >= 2);
    report.total_threat_score = clamp_i32(highest_border_score, 0, 100);

    if (report.known_enemy_total_strength > 0) {
        report.power_ratio_pct = clamp_i32(
            (report.own_total_strength * 100) / std::max(1, report.known_enemy_total_strength), 10, 500);
    } else {
        report.power_ratio_pct = (report.own_total_strength > 0) ? 180 : 100;
    }

    last_report_ = report;
    return report;
}

// ============================================================================
// GoalManager
// ============================================================================

void GoalManager::upsert_goal(
    GoalType type,
    std::int32_t score,
    std::uint8_t target_nation,
    std::uint16_t target_province,
    economy::ResourceId res,
    simulation::WorldTime now,
    const char* reason_es) {
    for (StrategicGoal& g : goals_) {
        if (g.type == type && g.status == GoalStatus::Active) {
            g.priority_score = score;
            g.target_nation = target_nation;
            g.target_province = target_province;
            g.target_resource = res;
            g.last_eval_time = now;
            std::snprintf(g.reason, sizeof(g.reason), "%s", reason_es);
            return;
        }
    }
    StrategicGoal g;
    g.goal_id = next_goal_id_++;
    g.type = type;
    g.status = GoalStatus::Active;
    g.priority_score = score;
    g.target_nation = target_nation;
    g.target_province = target_province;
    g.target_resource = res;
    g.created_time = now;
    g.last_eval_time = now;
    std::snprintf(g.reason, sizeof(g.reason), "%s", reason_es);
    goals_.push_back(g);
}

void GoalManager::update_goals(
    const AIContext& ctx,
    const PersonalityWeights& weights,
    const EconomicPlan& econ_plan,
    const ThreatReport& threats,
    const DoctrineManager& doctrine) {
    // Limpiar objetivos antiguos y reevaluar según la realidad actual.
    goals_.clear();

    const bool has_sup = threats.power_ratio_pct >= ctx.config->offensive_power_ratio_pct;
    const auto dc = build_doctrine_ctx(ctx, econ_plan, threats, has_sup);

    if (econ_plan.in_crisis || econ_plan.deficit_money || econ_plan.deficit_food) {
        const auto adv = doctrine.evaluate_context(DoctrineCategory::Economy, dc);
        const std::int32_t score = clamp_i32((85 * weights.economy) / 100 + adv.total_modifier, 10, 200);
        upsert_goal(GoalType::AvoidEconomicCrisis, score, world::kNoNation, econ_plan.key_economic_province,
                    econ_plan.scarce_resource, ctx.now,
                    "Déficit o reservas bajas exigen estabilizar la economía");
    }

    if (econ_plan.deficit_food || econ_plan.deficit_iron || econ_plan.deficit_oil || econ_plan.deficit_coal) {
        const std::int32_t score = clamp_i32((68 * weights.economy) / 100, 10, 180);
        upsert_goal(GoalType::SecureScarceResource, score, threats.primary_rival, world::kNoProvince,
                    econ_plan.scarce_resource, ctx.now,
                    "Recurso estratégico escaso limita el crecimiento nacional");
    }

    if (threats.capital_in_danger || threats.total_threat_score >= 55) {
        const auto adv = doctrine.evaluate_context(DoctrineCategory::Defense, dc);
        const std::int32_t score = clamp_i32((90 * weights.defense) / 100 + adv.total_modifier, 15, 220);
        upsert_goal(GoalType::DefendStrategicProvince, score, threats.primary_rival,
                    threats.most_threatened_province, economy::ResourceId::Food, ctx.now,
                    "Capital o provincia estratégica bajo amenaza directa");
    }

    if (!threats.borders.empty() && threats.total_threat_score >= 30) {
        const std::int32_t score = clamp_i32((64 * weights.defense) / 100, 10, 175);
        upsert_goal(GoalType::ReinforceVulnerableBorder, score, threats.primary_rival,
                    threats.most_threatened_province, economy::ResourceId::Food, ctx.now,
                    "Cobertura fronteriza insuficiente ante vecinos activos");
    }

    if (threats.two_front_risk) {
        const auto adv = doctrine.evaluate_context(DoctrineCategory::Diplomacy, dc);
        const std::int32_t score = clamp_i32((84 * weights.diplomacy) / 100 + adv.total_modifier, 15, 210);
        upsert_goal(GoalType::AvoidTwoFrontWar, score, threats.primary_rival, world::kNoProvince,
                    economy::ResourceId::Money, ctx.now,
                    "Riesgo de guerra simultánea en dos frentes");
    }

    if (threats.power_ratio_pct < 90 || ctx.diplo->count_allies(ctx.nation_id) == 0U) {
        const std::int32_t score = clamp_i32((58 * weights.diplomacy) / 100, 10, 165);
        upsert_goal(GoalType::SeekAlly, score, world::kNoNation, world::kNoProvince,
                    economy::ResourceId::Money, ctx.now,
                    "Buscar respaldo diplomático para equilibrar el poder regional");
    }

    if (has_sup && !econ_plan.in_crisis && !threats.two_front_risk) {
        const auto adv = doctrine.evaluate_context(DoctrineCategory::Offense, dc);
        const std::int32_t score = clamp_i32((72 * weights.expansion) / 100 + adv.total_modifier, 10, 195);
        upsert_goal(GoalType::ConquerImportantRegion, score, threats.primary_rival, world::kNoProvince,
                    economy::ResourceId::Food, ctx.now,
                    "Superioridad militar y solvencia permiten evaluar ofensiva");
    }

    if (threats.active_war_fronts > 0 && threats.primary_rival != world::kNoNation) {
        const std::int32_t score = clamp_i32((78 * weights.military) / 100, 15, 200);
        upsert_goal(GoalType::EliminateMilitaryThreat, score, threats.primary_rival, world::kNoProvince,
                    economy::ResourceId::Iron, ctx.now,
                    "Guerra activa requiere neutralizar la capacidad rival");
    }

    if (threats.own_total_strength < 12) {
        upsert_goal(GoalType::RecoverFromDefeat, 92, world::kNoNation, ctx.capital_province(ctx.nation_id),
                    economy::ResourceId::Food, ctx.now,
                    "Fuerza militar debilitada: reorganizar y reconstruir tropas");
    }

    std::sort(goals_.begin(), goals_.end(), [](const StrategicGoal& a, const StrategicGoal& b) {
        return a.priority_score > b.priority_score;
    });
}

const StrategicGoal* GoalManager::primary_goal() const noexcept {
    if (goals_.empty()) return nullptr;
    return &goals_[0];
}

// ============================================================================
// DecisionEngine
// ============================================================================

int DecisionEngine::choose_best(
    std::uint8_t nation_id,
    simulation::WorldTime now,
    const std::vector<DecisionOption>& options,
    const char* error_note) noexcept {
    if (options.empty()) return -1;
    int best_idx = 0;
    std::int32_t best_score = options[0].total_score;
    for (std::size_t i = 1; i < options.size(); ++i) {
        if (options[i].total_score > best_score) {
            best_score = options[i].total_score;
            best_idx = static_cast<int>(i);
        }
    }
    const DecisionOption& win = options[static_cast<std::size_t>(best_idx)];
    record_direct(nation_id, now, win.domain.c_str(), win.total_score,
                  static_cast<std::int32_t>(options.size()),
                  win.doctrine_used.c_str(), win.reason_es.c_str(), error_note);
    return best_idx;
}

void DecisionEngine::record_direct(
    std::uint8_t nation_id,
    simulation::WorldTime now,
    const char* category,
    std::int32_t score,
    std::int32_t alternatives,
    const char* doctrine_ref,
    const char* summary,
    const char* error_note) noexcept {
    AIDecisionRecord& rec = log_[log_head_];
    rec = AIDecisionRecord{};
    rec.world_time = now;
    rec.nation_id = nation_id;
    rec.winning_score = score;
    rec.alternatives_evaluated = alternatives;
    std::snprintf(rec.category, sizeof(rec.category), "%s", category ? category : "Estrategia");
    std::snprintf(rec.doctrine_ref, sizeof(rec.doctrine_ref), "%s",
                  (doctrine_ref && doctrine_ref[0]) ? doctrine_ref : "Evaluación heurística");
    std::snprintf(rec.action_summary, sizeof(rec.action_summary), "%s", summary ? summary : "");
    if (error_note && error_note[0]) {
        std::snprintf(rec.error_note, sizeof(rec.error_note), "%s", error_note);
    }
    log_head_ = (log_head_ + 1U) % kDecisionLogCapacity;
    if (log_count_ < kDecisionLogCapacity) {
        ++log_count_;
    }
}

const AIDecisionRecord* DecisionEngine::recent(std::size_t reverse_index) const noexcept {
    if (reverse_index >= log_count_) return nullptr;
    const std::size_t idx =
        (log_head_ + kDecisionLogCapacity - 1U - reverse_index) % kDecisionLogCapacity;
    return &log_[idx];
}

// ============================================================================
// StrategicPlanner
// ============================================================================

Campaign* StrategicPlanner::create_or_update_campaign(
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
    const char* risk_summary) {
    for (Campaign& c : campaigns_) {
        if (c.status != CampaignStatus::Completed && c.status != CampaignStatus::Cancelled &&
            c.kind == kind && c.target_province == target_province) {
            c.required_strength = required_strength;
            c.estimated_risk_pct = estimated_risk_pct;
            c.last_update_time = now;
            return &c;
        }
    }
    if (campaigns_.size() >= kMaxCampaignsPerNation) {
        // Reutilizar hueco terminado/cancelado
        campaigns_.erase(
            std::remove_if(campaigns_.begin(), campaigns_.end(), [](const Campaign& c) {
                return c.status == CampaignStatus::Completed || c.status == CampaignStatus::Cancelled;
            }),
            campaigns_.end());
        if (campaigns_.size() >= kMaxCampaignsPerNation) {
            return nullptr;
        }
    }
    Campaign c;
    c.campaign_id = next_campaign_id_++;
    c.kind = kind;
    c.status = CampaignStatus::Planning;
    c.target_nation = target_nation;
    c.target_province = target_province;
    c.staging_province = staging_province;
    c.required_strength = required_strength;
    c.estimated_risk_pct = estimated_risk_pct;
    c.is_amphibious = is_amphibious;
    c.started_time = now;
    c.last_update_time = now;
    std::snprintf(c.start_condition, sizeof(c.start_condition), "%s", start_cond ? start_cond : "Fuerza suficiente");
    std::snprintf(c.cancel_condition, sizeof(c.cancel_condition), "%s", cancel_cond ? cancel_cond : "Pérdida de ventaja o paz");
    std::snprintf(c.risk_summary, sizeof(c.risk_summary), "%s", risk_summary ? risk_summary : "Riesgo evaluado");
    campaigns_.push_back(c);
    ++campaigns_created_;
    return &campaigns_.back();
}

void StrategicPlanner::prune_and_validate(const AIContext& ctx, std::int32_t& out_cancelled_count) {
    if (ctx.world == nullptr || ctx.diplo == nullptr) return;
    for (Campaign& c : campaigns_) {
        if (c.status == CampaignStatus::Completed || c.status == CampaignStatus::Cancelled) {
            continue;
        }
        if (c.kind == CampaignKind::ProvinceOffensive || c.kind == CampaignKind::AmphibiousInvasion) {
            if (c.target_province < ctx.world->provinces.size() &&
                ctx.world->provinces[c.target_province].nation_id == ctx.nation_id) {
                c.status = CampaignStatus::Completed;
                continue;
            }
            if (c.target_nation != world::kNoNation && !ctx.diplo->is_at_war(ctx.nation_id, c.target_nation)) {
                c.status = CampaignStatus::Cancelled;
                ++campaigns_cancelled_;
                ++out_cancelled_count;
                continue;
            }
            if (c.estimated_risk_pct > 82) {
                c.status = CampaignStatus::Cancelled;
                ++campaigns_cancelled_;
                ++out_cancelled_count;
                continue;
            }
        }
    }
    if (campaigns_.size() > kMaxCampaignsPerNation) {
        campaigns_.erase(
            std::remove_if(campaigns_.begin(), campaigns_.end(), [](const Campaign& c) {
                return c.status == CampaignStatus::Completed || c.status == CampaignStatus::Cancelled;
            }),
            campaigns_.end());
    }
}

std::uint32_t StrategicPlanner::active_count() const noexcept {
    std::uint32_t n = 0U;
    for (const Campaign& c : campaigns_) {
        if (c.status == CampaignStatus::Planning ||
            c.status == CampaignStatus::Gathering ||
            c.status == CampaignStatus::Executing) {
            ++n;
        }
    }
    return n;
}

// ============================================================================
// EconomicAI
// ============================================================================

EconomicPlan EconomicAI::analyze(const AIContext& ctx) const {
    EconomicPlan plan;
    if (ctx.econ == nullptr || ctx.world == nullptr) {
        last_plan_ = plan;
        return plan;
    }
    const auto* ne = ctx.econ->nation_economy(ctx.nation_id);
    if (ne == nullptr) {
        last_plan_ = plan;
        return plan;
    }

    const auto& food = ne->resources[static_cast<std::size_t>(economy::ResourceId::Food)];
    const auto& wood = ne->resources[static_cast<std::size_t>(economy::ResourceId::Wood)];
    const auto& iron = ne->resources[static_cast<std::size_t>(economy::ResourceId::Iron)];
    const auto& coal = ne->resources[static_cast<std::size_t>(economy::ResourceId::Coal)];
    const auto& oil = ne->resources[static_cast<std::size_t>(economy::ResourceId::Oil)];
    const auto& money = ne->resources[static_cast<std::size_t>(economy::ResourceId::Money)];

    plan.deficit_food = (food.net_variation < 0) || (food.stock < ctx.config->min_food_reserve);
    plan.deficit_wood = (wood.net_variation < 0) || (wood.stock < 40);
    plan.deficit_iron = (iron.net_variation < 0) || (iron.stock < 35);
    plan.deficit_coal = (coal.net_variation < 0) || (coal.stock < 35);
    plan.deficit_oil = (oil.net_variation < 0) || (oil.stock < 15);
    plan.deficit_money = (ne->balance < 0) || (money.stock < ctx.config->min_money_reserve);

    const std::int64_t upkeep_money = ne->military_upkeep[static_cast<std::size_t>(economy::ResourceId::Money)];
    const std::int64_t inc = std::max<std::int64_t>(1, ne->income);
    plan.upkeep_to_income_pct = static_cast<std::int32_t>(std::min<std::int64_t>(200, (upkeep_money * 100) / inc));

    plan.in_crisis = ne->any_shortage ||
                     (money.stock < ctx.config->min_money_reserve / 2) ||
                     (food.stock < ctx.config->min_food_reserve / 2) ||
                     (plan.upkeep_to_income_pct > ctx.config->max_upkeep_to_income_pct + 15);

    plan.allow_recruitment = !plan.in_crisis &&
                             money.stock >= ctx.config->min_money_reserve &&
                             food.stock >= ctx.config->min_food_reserve &&
                             plan.upkeep_to_income_pct < ctx.config->max_upkeep_to_income_pct;

    // Identificar el recurso más escaso en relación con su consumo.
    std::int64_t min_stock = food.stock;
    plan.scarce_resource = economy::ResourceId::Food;
    auto check_res = [&](economy::ResourceId rid, std::int64_t st) {
        if (st < min_stock) {
            min_stock = st;
            plan.scarce_resource = rid;
        }
    };
    check_res(economy::ResourceId::Wood, wood.stock);
    check_res(economy::ResourceId::Iron, iron.stock);
    check_res(economy::ResourceId::Coal, coal.stock);
    check_res(economy::ResourceId::Oil, oil.stock);
    check_res(economy::ResourceId::Money, money.stock / 2);

    // Provincia económicamente más importante de la nación.
    std::int64_t best_val = -1;
    for (const world::Province& p : ctx.world->provinces) {
        if (p.nation_id != ctx.nation_id) continue;
        if (const auto* pe = ctx.econ->province_economy(p.id)) {
            const std::int64_t val = pe->effective_production + pe->tax_income;
            if (val > best_val) {
                best_val = val;
                plan.key_economic_province = p.id;
            }
        }
    }

    plan.reserve_ratio_pct = clamp_i32(static_cast<std::int32_t>((money.stock * 100) / std::max<std::int64_t>(1, ctx.config->min_money_reserve)), 0, 300);
    std::snprintf(plan.summary, sizeof(plan.summary), "%s (mant. %d%% ingr., escaso: %s)",
                  plan.in_crisis ? "Crisis económica" : (plan.allow_recruitment ? "Solvente" : "Austeridad"),
                  plan.upkeep_to_income_pct,
                  economy::resource_name_es(plan.scarce_resource));
    last_plan_ = plan;
    return plan;
}

military::UnitType EconomicAI::pick_unit_type(
    const AIContext& ctx,
    const PersonalityWeights& weights,
    const ThreatReport& threats,
    std::uint16_t province_id) const noexcept {
    const auto* ne = ctx.econ->nation_economy(ctx.nation_id);
    if (ne == nullptr) return military::UnitType::Infantry;

    const bool is_coastal = (province_id < ctx.world->provinces.size() &&
                             ctx.world->provinces[province_id].is_coastal);
    const std::int64_t oil = ne->resources[static_cast<std::size_t>(economy::ResourceId::Oil)].stock;
    const std::int64_t iron = ne->resources[static_cast<std::size_t>(economy::ResourceId::Iron)].stock;

    // Si hay costa y no disponemos de transporte propio, considerar fabricar uno si somos solventes.
    if (is_coastal && oil >= 12 && iron >= 60) {
        bool has_transport = false;
        for (const military::Army& a : ctx.mil->armies()) {
            if (a.is_alive() && a.owner_nation == ctx.nation_id &&
                a.transport_capacity_total(ctx.mil->config()) > 0) {
                has_transport = true;
                break;
            }
        }
        if (!has_transport && ctx.mil->can_afford_units(ctx.nation_id, military::UnitType::Transport, 1)) {
            return military::UnitType::Transport;
        }
    }

    if (weights.military >= 120 && oil >= 20 && iron >= 75 &&
        ctx.mil->can_afford_units(ctx.nation_id, military::UnitType::Artillery, 1)) {
        return military::UnitType::Artillery;
    }
    if (threats.power_ratio_pct < 90 &&
        ctx.mil->can_afford_units(ctx.nation_id, military::UnitType::Infantry, 2)) {
        return military::UnitType::Infantry;
    }
    return military::UnitType::Infantry;
}

void EconomicAI::execute(
    const AIContext& ctx,
    const PersonalityWeights& weights,
    const EconomicPlan& plan,
    const ThreatReport& threats,
    DecisionEngine& decisions,
    std::int32_t& out_recruited,
    std::int32_t& out_errors) {
    if (ctx.world == nullptr || ctx.econ == nullptr || ctx.mil == nullptr || ctx.doctrine == nullptr) {
        return;
    }

    const auto dc = build_doctrine_ctx(ctx, plan, threats, threats.power_ratio_pct >= 125);
    const DoctrineAdvice advice = ctx.doctrine->evaluate_context(DoctrineCategory::Economy, dc);

    // Permitir reclutamiento de emergencia únicamente si la capital está en peligro mortal.
    const bool emergency_defense = threats.capital_in_danger && threats.own_total_strength < 15;
    if (!plan.allow_recruitment && !emergency_defense) {
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "%s frena reclutamiento por solvencia (mant. %d%%, escaso: %s).",
                      ctx.nation_name(ctx.nation_id),
                      plan.upkeep_to_income_pct,
                      economy::resource_name_es(plan.scarce_resource));
        decisions.record_direct(ctx.nation_id, ctx.now, "Economía",
                                60 + advice.total_modifier, 2,
                                advice.primary_principle.empty() ? "Solvencia económica" : advice.primary_principle.c_str(),
                                buf);
        return;
    }

    std::uint16_t recruit_pid = (threats.most_threatened_province != world::kNoProvince)
                              ? threats.most_threatened_province
                              : ctx.capital_province(ctx.nation_id);
    if (recruit_pid == world::kNoProvince || ctx.world->provinces[recruit_pid].nation_id != ctx.nation_id) {
        recruit_pid = ctx.capital_province(ctx.nation_id);
    }
    if (recruit_pid == world::kNoProvince) {
        ++out_errors;
        return;
    }

    std::int32_t orders = 0;
    while (orders < ctx.config->max_recruits_per_econ_eval) {
        const military::UnitType ut = pick_unit_type(ctx, weights, threats, recruit_pid);
        const std::int32_t qty = (ut == military::UnitType::Infantry && !plan.deficit_food) ? 2 : 1;
        if (!ctx.mil->can_afford_units(ctx.nation_id, ut, qty)) {
            if (ut != military::UnitType::Infantry ||
                !ctx.mil->can_afford_units(ctx.nation_id, military::UnitType::Infantry, 1)) {
                break;
            }
        }
        const std::int32_t final_qty = ctx.mil->can_afford_units(ctx.nation_id, ut, qty) ? qty : 1;
        const auto err = ctx.mil->order_unit_production(ctx.nation_id, recruit_pid, ut, final_qty);
        if (!err.is_ok()) {
            ++out_errors;
            break;
        }
        out_recruited += final_qty;
        ++orders;

        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "%s recluta %d %s en %s (mant. %d%%, saldo sostenible).",
                      ctx.nation_name(ctx.nation_id),
                      final_qty,
                      ctx.mil->config().units[static_cast<std::size_t>(ut)].name_es,
                      ctx.province_name(recruit_pid),
                      plan.upkeep_to_income_pct);
        decisions.record_direct(ctx.nation_id, ctx.now, "Economía",
                                75 + advice.total_modifier, 3,
                                advice.primary_principle.empty() ? "Solvencia antes que reclutamiento" : advice.primary_principle.c_str(),
                                buf);
    }
}

// ============================================================================
// LogisticsAI (operaciones anfibias estrictamente marítimas)
// ============================================================================

bool LogisticsAI::validate_naval_crossing(
    const AIContext& ctx,
    std::uint32_t fleet_id,
    std::uint16_t dest_province,
    std::int32_t army_cargo_weight,
    std::vector<std::uint32_t>& out_route,
    std::int32_t& out_risk_pct) const noexcept {
    out_route.clear();
    out_risk_pct = 100;
    if (ctx.mil == nullptr || ctx.world == nullptr || ctx.intel == nullptr) return false;
    const military::Army* fleet = ctx.mil->find_army(fleet_id);
    if (fleet == nullptr || !fleet->is_alive() || fleet->domain != military::UnitDomain::Naval) {
        return false;
    }

    const std::int32_t cap = fleet->transport_capacity_total(ctx.mil->config());
    const std::int32_t used = fleet->cargo_used(ctx.mil->config());
    if (cap - used < army_cargo_weight) {
        return false;
    }

    float dist_px = 0.0f;
    std::int64_t travel_sec = 0;
    const auto err = ctx.mil->find_naval_route_to_province(fleet_id, dest_province, out_route, dist_px, travel_sec);
    if (!err.is_ok() || out_route.empty()) {
        return false;
    }
    if (!ctx.mil->naval_graph().validate_path(out_route)) {
        out_route.clear();
        return false;
    }

    // Estimación de riesgo basada en niebla de guerra (contactos navales enemigos conocidos).
    std::int32_t risk = 22;
    const NationIntelView* view = ctx.intel->nation_view(ctx.nation_id);
    if (view != nullptr) {
        for (const ObservedArmyContact& c : view->observed_contacts) {
            if (c.domain == military::UnitDomain::Naval &&
                ctx.diplo->is_at_war(ctx.nation_id, c.owner_nation)) {
                risk += 28;
            }
        }
        const ProvinceIntel& pi = view->provinces[dest_province];
        if (pi.level != KnowledgeLevel::Unknown && pi.estimated_strength > 20) {
            risk += 25;
        }
    }
    if (dist_px > 260.0f) risk += 15;
    out_risk_pct = clamp_i32(risk, 5, 99);
    return true;
}

bool LogisticsAI::plan_and_execute_amphibious(
    const AIContext& ctx,
    const ThreatReport& threats,
    StrategicPlanner& planner,
    DecisionEngine& decisions,
    std::int32_t& out_amphibious_planned) {
    if (ctx.world == nullptr || ctx.mil == nullptr || ctx.diplo == nullptr) return false;

    // 1. Buscar una flota propia con capacidad de transporte disponible.
    const military::Army* fleet = nullptr;
    for (const military::Army& a : ctx.mil->armies()) {
        if (!a.is_alive() || a.owner_nation != ctx.nation_id) continue;
        if (a.domain == military::UnitDomain::Naval &&
            a.transport_capacity_total(ctx.mil->config()) > 0 &&
            a.state != military::OperationalState::InCombat) {
            fleet = &a;
            break;
        }
    }
    if (fleet == nullptr) return false;

    // Si ya lleva tropas embarcadas, intentar navegar hacia la costa objetivo o desembarcar.
    if (fleet->is_carrying_troops()) {
        for (Campaign& c : planner.campaigns_mut()) {
            if (!c.is_amphibious || c.transport_fleet_id != fleet->id) continue;
            if (c.status == CampaignStatus::Completed || c.status == CampaignStatus::Cancelled) continue;

            if (fleet->location_province == c.target_province &&
                fleet->state != military::OperationalState::InTransit) {
                const auto derr = ctx.mil->order_disembark(fleet->id, c.target_province);
                if (derr.is_ok()) {
                    c.status = CampaignStatus::Executing;
                    char buf[160];
                    std::snprintf(buf, sizeof(buf),
                                  "%s inicia desembarco anfibio en %s con flota #%u.",
                                  ctx.nation_name(ctx.nation_id),
                                  ctx.province_name(c.target_province),
                                  fleet->id);
                    decisions.record_direct(ctx.nation_id, ctx.now, "Anfibio",
                                            82, 1, "Ventana favorable de desembarco", buf);
                    return true;
                }
            } else if (fleet->state == military::OperationalState::Active) {
                std::vector<std::uint32_t> nroute;
                std::int32_t risk = 0;
                if (validate_naval_crossing(ctx, fleet->id, c.target_province, 0, nroute, risk) && risk < 80) {
                    const auto merr = ctx.mil->issue_move_order(fleet->id, c.target_province);
                    if (merr.is_ok()) {
                        c.naval_route = nroute;
                        c.status = CampaignStatus::Executing;
                        return true;
                    }
                } else {
                    c.status = CampaignStatus::Cancelled;
                    char buf[160];
                    std::snprintf(buf, sizeof(buf),
                                  "%s cancela cruce anfibio hacia %s (riesgo naval %d%%).",
                                  ctx.nation_name(ctx.nation_id),
                                  ctx.province_name(c.target_province), risk);
                    decisions.record_direct(ctx.nation_id, ctx.now, "Anfibio",
                                            40, 2, "Seguridad de convoyes anfibios", buf);
                }
            }
        }
        return false;
    }

    // 2. Buscar provincia costera/isla enemiga en guerra accesible por mar.
    std::uint16_t target_pid = world::kNoProvince;
    std::uint8_t target_nid = world::kNoNation;
    std::int32_t best_risk = 999;
    std::vector<std::uint32_t> best_route;

    for (const world::Province& p : ctx.world->provinces) {
        if (!p.is_coastal || p.nation_id == ctx.nation_id || p.nation_id >= kMaxAINations) continue;
        if (!ctx.diplo->is_at_war(ctx.nation_id, p.nation_id)) continue;

        // Comprobar si hay un ejército terrestre propio en el puerto de la flota listo para embarcar.
        std::vector<std::uint32_t> nroute;
        std::int32_t risk = 0;
        if (!validate_naval_crossing(ctx, fleet->id, p.id, 1, nroute, risk)) continue;
        if (risk < best_risk) {
            best_risk = risk;
            best_route = nroute;
            target_pid = p.id;
            target_nid = p.nation_id;
        }
    }
    if (target_pid == world::kNoProvince || best_risk >= 78) return false;

    // 3. Buscar ejército terrestre compatible en el puerto actual de la flota.
    if (fleet->location_province == world::kNoProvince) return false;
    const military::Army* passenger = nullptr;
    std::int32_t passenger_weight = 0;
    for (const military::Army& a : ctx.mil->armies()) {
        if (!a.is_alive() || a.owner_nation != ctx.nation_id) continue;
        if (a.domain != military::UnitDomain::Land || a.location_province != fleet->location_province) continue;
        if (a.state != military::OperationalState::Active) continue;
        std::int32_t w = 0;
        for (const auto& ug : a.units) {
            w += ug.quantity * ctx.mil->config().units[static_cast<std::size_t>(ug.type)].cargo_weight;
        }
        if (w > 0 && w <= (fleet->transport_capacity_total(ctx.mil->config()) - fleet->cargo_used(ctx.mil->config()))) {
            passenger = &a;
            passenger_weight = w;
            break;
        }
    }
    if (passenger == nullptr) return false;

    const auto dc = build_doctrine_ctx(ctx, EconomicPlan{}, threats, true, false, true, best_risk >= 65);
    const auto adv = ctx.doctrine->evaluate_context(DoctrineCategory::Naval, dc);

    const auto eerr = ctx.mil->order_embark(passenger->id, fleet->id);
    if (!eerr.is_ok()) return false;

    Campaign* camp = planner.create_or_update_campaign(
        CampaignKind::AmphibiousInvasion, target_nid, target_pid, fleet->location_province,
        passenger_weight * 5, best_risk, true, ctx.now,
        "Embarque completado y ruta marítima libre",
        "Superioridad naval rival o pérdida de transporte",
        "Cruce validado sobre grafo marítimo sin tierra");
    if (camp != nullptr) {
        camp->transport_fleet_id = fleet->id;
        camp->assigned_armies.push_back(passenger->id);
        camp->naval_route = best_route;
        camp->embarked = true;
        camp->status = CampaignStatus::Gathering;
    }
    ++out_amphibious_planned;

    char buf[160];
    std::snprintf(buf, sizeof(buf),
                  "%s embarca tropas en %s para invasión anfibia a %s (riesgo %d%%, ruta naval %u nod.).",
                  ctx.nation_name(ctx.nation_id),
                  ctx.province_name(fleet->location_province),
                  ctx.province_name(target_pid),
                  best_risk,
                  static_cast<unsigned int>(best_route.size()));
    decisions.record_direct(ctx.nation_id, ctx.now, "Anfibio",
                            78 + adv.total_modifier, 2,
                            adv.primary_principle.empty() ? "Seguridad de convoyes anfibios" : adv.primary_principle.c_str(),
                            buf);
    return true;
}

// ============================================================================
// TacticalAI
// ============================================================================

void TacticalAI::execute(
    const AIContext& ctx,
    const ThreatReport& threats,
    DecisionEngine& decisions,
    std::int32_t& out_retreats,
    std::int32_t& out_errors) {
    if (ctx.mil == nullptr || ctx.world == nullptr) return;

    // 1. Retiradas tácticas en batallas claramente desfavorables o con moral crítica.
    for (const military::ActiveBattle& b : ctx.mil->active_battles()) {
        std::uint32_t my_army_id = military::kInvalidMilitaryId;
        std::uint32_t en_army_id = military::kInvalidMilitaryId;
        if (b.attacker_nation == ctx.nation_id) {
            my_army_id = b.attacker_army_id;
            en_army_id = b.defender_army_id;
        } else if (b.defender_nation == ctx.nation_id) {
            my_army_id = b.defender_army_id;
            en_army_id = b.attacker_army_id;
        } else {
            continue;
        }

        const military::Army* my_a = ctx.mil->find_army(my_army_id);
        const military::Army* en_a = ctx.mil->find_army(en_army_id);
        if (my_a == nullptr || en_a == nullptr || !my_a->is_alive()) continue;

        const std::int32_t my_p = army_power(*ctx.mil, *my_a, false);
        const std::int32_t en_p = army_power(*ctx.mil, *en_a, true);
        const bool severely_outnumbered = (my_p * 100) < (en_p * ctx.config->retreat_power_ratio_pct);
        const bool critical_morale = my_a->morale < 30;

        if (severely_outnumbered || critical_morale) {
            const auto err = ctx.mil->order_retreat(my_a->id);
            if (err.is_ok()) {
                ++out_retreats;
                char buf[160];
                std::snprintf(buf, sizeof(buf),
                              "%s ordena retirada táctica en %s (fuerza %d vs %d, moral %d%%).",
                              ctx.nation_name(ctx.nation_id),
                              ctx.province_name(b.province_id),
                              my_p, en_p, my_a->morale);
                decisions.record_direct(ctx.nation_id, ctx.now, "Táctica",
                                        84, 2, "Retirada táctica ante desventaja severa", buf);
            }
        }
    }

    // 2. División de pilas excesivamente grandes (> umbral regla 20/50).
    std::vector<std::uint32_t> my_ids = ctx.mil->armies_of_nation(ctx.nation_id);
    for (std::uint32_t aid : my_ids) {
        const military::Army* a = ctx.mil->find_army(aid);
        if (a == nullptr || !a->is_alive() || a->domain != military::UnitDomain::Land) continue;
        if (a->state != military::OperationalState::Active) continue;

        const std::int32_t qty = a->total_quantity();
        if (qty >= ctx.config->stack_split_threshold && !a->units.empty()) {
            const auto& ug = a->units[0];
            if (ug.quantity >= 12) {
                std::uint32_t new_id = military::kInvalidMilitaryId;
                const auto serr = ctx.mil->split_army(aid, ug.type, ug.quantity / 2, new_id);
                if (serr.is_ok()) {
                    char buf[160];
                    std::snprintf(buf, sizeof(buf),
                                  "%s divide pila de %d uds. en %s para mantener eficiencia (regla 20/50).",
                                  ctx.nation_name(ctx.nation_id), qty,
                                  ctx.province_name(a->location_province));
                    decisions.record_direct(ctx.nation_id, ctx.now, "Táctica",
                                            70, 2, "Control de tamaño de pila (regla 20/50)", buf);
                    break;
                }
            }
        }
    }

    // 3. Fusión de pequeños destacamentos del mismo dominio en la misma provincia/nodo naval.
    for (std::size_t i = 0; i < my_ids.size(); ++i) {
        const military::Army* a = ctx.mil->find_army(my_ids[i]);
        if (a == nullptr || !a->is_alive() || a->state != military::OperationalState::Active) continue;
        if (a->location_province == world::kNoProvince || a->total_quantity() >= ctx.config->optimal_stack_target) continue;
        if (a->is_carrying_troops()) continue;
        for (std::size_t j = i + 1U; j < my_ids.size(); ++j) {
            const military::Army* b = ctx.mil->find_army(my_ids[j]);
            if (b == nullptr || !b->is_alive() || b->state != military::OperationalState::Active) continue;
            if (b->is_carrying_troops()) continue;
            const bool same_spot = (a->domain == military::UnitDomain::Naval)
                                 ? (a->naval_node_id != military::kInvalidNavalNode && a->naval_node_id == b->naval_node_id)
                                 : (a->location_province == b->location_province);
            if (a->domain == b->domain && same_spot &&
                a->total_quantity() + b->total_quantity() <= ctx.config->stack_split_threshold) {
                const auto merr = ctx.mil->merge_armies(a->id, b->id);
                if (merr.is_ok()) {
                    break;
                } else {
                    ++out_errors;
                }
            }
        }
    }

    // 4. Ataque a distancia con artillería/cruceros si existe enemigo observado en rango.
    (void)threats;
    for (std::uint32_t aid : my_ids) {
        const military::Army* a = ctx.mil->find_army(aid);
        if (a == nullptr || !a->is_alive() || a->state != military::OperationalState::Active) continue;
        const auto br = ctx.mil->evaluate_army_strength(a->id, true, a->location_province);
        if (br.max_range_hops == 0 || a->location_province == world::kNoProvince) continue;
        const world::Province& p = ctx.world->provinces[a->location_province];
        for (const world::ProvinceNeighbor& nb : p.neighbors) {
            const std::uint8_t other = ctx.world->provinces[nb.province_id].nation_id;
            if (ctx.diplo->is_at_war(ctx.nation_id, other)) {
                const auto* pi = ctx.intel->province_intel(ctx.nation_id, nb.province_id);
                if (pi != nullptr && pi->estimated_units > 0) {
                    ctx.mil->issue_ranged_attack(a->id, nb.province_id);
                    break;
                }
            }
        }
    }
}

// ============================================================================
// MilitaryAI
// ============================================================================

std::uint16_t MilitaryAI::find_key_defense_province(
    const AIContext& ctx,
    const ThreatReport& threats) const noexcept {
    if (threats.capital_in_danger) {
        return ctx.capital_province(ctx.nation_id);
    }
    if (threats.most_threatened_province != world::kNoProvince) {
        return threats.most_threatened_province;
    }
    return ctx.capital_province(ctx.nation_id);
}

void MilitaryAI::execute(
    const AIContext& ctx,
    const PersonalityWeights& weights,
    const EconomicPlan& econ_plan,
    const ThreatReport& threats,
    StrategicPlanner& planner,
    LogisticsAI& logistics,
    DecisionEngine& decisions,
    std::int32_t& out_amph_planned,
    std::int32_t& out_errors) {
    if (ctx.world == nullptr || ctx.mil == nullptr || ctx.diplo == nullptr || ctx.intel == nullptr) return;

    std::int32_t cancelled = 0;
    planner.prune_and_validate(ctx, cancelled);

    const std::uint16_t key_def = find_key_defense_province(ctx, threats);
    const std::uint16_t capital = ctx.capital_province(ctx.nation_id);
    std::int32_t orders_issued = 0;

    // 1. Mantener al menos una campaña defensiva si hay amenaza real o capital expuesta.
    if (key_def != world::kNoProvince && threats.total_threat_score >= 45) {
        planner.create_or_update_campaign(
            threats.capital_in_danger ? CampaignKind::IndustrialDefense : CampaignKind::BorderDefense,
            threats.primary_rival, key_def, key_def,
            std::max(15, threats.known_enemy_total_strength / 2),
            threats.total_threat_score, false, ctx.now,
            "Amenaza fronteriza detectada",
            "Reducción del peligro en la frontera",
            "Cobertura defensiva y reserva de capital");
    }

    // 2. Listar ejércitos terrestres ociosos.
    std::vector<const military::Army*> idle_land;
    for (const military::Army& a : ctx.mil->armies()) {
        if (a.is_alive() && a.owner_nation == ctx.nation_id &&
            a.domain == military::UnitDomain::Land &&
            a.state == military::OperationalState::Active &&
            a.location_province != world::kNoProvince) {
            idle_land.push_back(&a);
        }
    }

    // 3. Evaluar ofensiva terrestre si estamos en guerra y disponemos de ventaja.
    bool launched_offense = false;
    if (threats.active_war_fronts > 0 && !idle_land.empty() && orders_issued < ctx.config->max_orders_per_military_eval) {
        const NationIntelView* view = ctx.intel->nation_view(ctx.nation_id);
        std::uint16_t best_target = world::kNoProvince;
        std::uint8_t best_enemy = world::kNoNation;
        std::int32_t best_score = -999;
        const military::Army* best_attacker = nullptr;

        for (const military::Army* a : idle_land) {
            // Nunca vaciar la capital si hay peligro sobre ella y es su única guarnición.
            if (a->location_province == capital && threats.capital_in_danger && idle_land.size() <= 1U) {
                continue;
            }
            const std::int32_t my_atk = army_power(*ctx.mil, *a, true);
            const world::Province& cur_p = ctx.world->provinces[a->location_province];
            for (const world::ProvinceNeighbor& nb : cur_p.neighbors) {
                const world::Province& np = ctx.world->provinces[nb.province_id];
                if (!ctx.diplo->is_at_war(ctx.nation_id, np.nation_id)) continue;
                const std::int32_t est_def = (view != nullptr && view->provinces[np.id].level != KnowledgeLevel::Unknown)
                                           ? view->provinces[np.id].estimated_strength
                                           : 8; // Estimación cautelosa si hay niebla
                const std::int32_t ratio = (my_atk * 100) / std::max(1, est_def);
                if (ratio >= ctx.config->offensive_power_ratio_pct) {
                    const std::int32_t score = ratio + (weights.expansion - 100) / 2;
                    if (score > best_score) {
                        best_score = score;
                        best_target = np.id;
                        best_enemy = np.nation_id;
                        best_attacker = a;
                    }
                }
            }
        }

        if (best_attacker != nullptr && best_target != world::kNoProvince) {
            const auto merr = ctx.mil->issue_move_order(best_attacker->id, best_target);
            if (merr.is_ok()) {
                ++orders_issued;
                launched_offense = true;
                planner.create_or_update_campaign(
                    CampaignKind::ProvinceOffensive, best_enemy, best_target, best_attacker->location_province,
                    army_power(*ctx.mil, *best_attacker, true),
                    clamp_i32(100 - best_score / 3, 10, 75), false, ctx.now,
                    "Superioridad local confirmada",
                    "Pérdida de ventaja o pacto de paz",
                    "Avance por eje terrestre contiguo");

                const auto dc = build_doctrine_ctx(ctx, econ_plan, threats, true);
                const auto adv = ctx.doctrine->evaluate_context(DoctrineCategory::Offense, dc);
                char buf[160];
                std::snprintf(buf, sizeof(buf),
                              "%s avanza desde %s hacia %s (superioridad local estimada, punt. %d).",
                              ctx.nation_name(ctx.nation_id),
                              ctx.province_name(best_attacker->location_province),
                              ctx.province_name(best_target),
                              best_score);
                decisions.record_direct(ctx.nation_id, ctx.now, "Militar",
                                        best_score + adv.total_modifier, 3,
                                        adv.primary_principle.empty() ? "Superioridad local y concentración" : adv.primary_principle.c_str(),
                                        buf);
            } else {
                ++out_errors;
            }
        }
    }

    // 4. Si sobran tropas en el interior seguro y una frontera está amenazada, reforzarla.
    if (key_def != world::kNoProvince && orders_issued < ctx.config->max_orders_per_military_eval) {
        for (const military::Army* a : idle_land) {
            if (launched_offense && orders_issued >= ctx.config->max_orders_per_military_eval) break;
            if (a->location_province == key_def) continue;
            if (a->location_province == capital && threats.capital_in_danger) continue;
            if (a->state != military::OperationalState::Active) continue;

            // Solo mover tropas de retaguardia sin contacto enemigo directo.
            bool touches_enemy = false;
            for (const world::ProvinceNeighbor& nb : ctx.world->provinces[a->location_province].neighbors) {
                if (ctx.diplo->is_at_war(ctx.nation_id, ctx.world->provinces[nb.province_id].nation_id)) {
                    touches_enemy = true;
                    break;
                }
            }
            if (touches_enemy) continue;

            std::vector<std::uint16_t> route;
            float dist = 0.0f;
            std::int64_t secs = 0;
            if (ctx.mil->find_route(a->id, key_def, route, dist, secs).is_ok() && route.size() > 1U) {
                if (ctx.mil->issue_move_order(a->id, key_def).is_ok()) {
                    ++orders_issued;
                    const auto dc = build_doctrine_ctx(ctx, econ_plan, threats, false);
                    const auto adv = ctx.doctrine->evaluate_context(DoctrineCategory::Defense, dc);
                    char buf[160];
                    std::snprintf(buf, sizeof(buf),
                                  "%s refuerza %s desde %s por amenaza detectada en frontera.",
                                  ctx.nation_name(ctx.nation_id),
                                  ctx.province_name(key_def),
                                  ctx.province_name(a->location_province));
                    decisions.record_direct(ctx.nation_id, ctx.now, "Militar",
                                            76 + adv.total_modifier, 2,
                                            adv.primary_principle.empty() ? "Defensa en profundidad de la capital" : adv.primary_principle.c_str(),
                                            buf);
                    break;
                }
            }
        }
    }

    // 5. Intentar planificación anfibia si hay guerra activa y flota disponible.
    if (threats.active_war_fronts > 0) {
        logistics.plan_and_execute_amphibious(ctx, threats, planner, decisions, out_amph_planned);
    }
}

// ============================================================================
// DiplomaticAI
// ============================================================================

void DiplomaticAI::execute(
    const AIContext& ctx,
    const PersonalityWeights& weights,
    const EconomicPlan& econ_plan,
    const ThreatReport& threats,
    DecisionEngine& decisions,
    std::int32_t& out_actions) {
    if (ctx.world == nullptr || ctx.diplo == nullptr || ctx.intel == nullptr || ctx.doctrine == nullptr) return;

    const std::size_t n_count = std::min(ctx.world->nations.size(), kMaxAINations);
    const NationIntelView* view = ctx.intel->nation_view(ctx.nation_id);

    // 1. Responder propuestas entrantes con evaluación contextual y de doctrina.
    const auto incoming = ctx.diplo->pending_proposals_for(ctx.nation_id);
    for (const DiplomaticProposal& pr : incoming) {
        const auto& rel = ctx.diplo->relation(ctx.nation_id, pr.from_nation);
        const std::int32_t other_pop = ctx.diplo->global_popularity(pr.from_nation);
        const bool common_enemy = ctx.diplo->share_common_enemy(ctx.nation_id, pr.from_nation);
        std::int32_t score = (weights.diplomacy - 100) / 2 + rel.opinion / 2 + (rel.trust - 50) / 2;
        if (common_enemy) score += 25;
        if (other_pop < 25) score -= 25;
        if (threats.two_front_risk) score += 30;
        if (pr.kind == DiplomaticProposalKind::Peace && econ_plan.in_crisis) score += 35;

        const bool accept = (score >= 10);
        if (accept) {
            ctx.diplo->accept_proposal(pr.proposal_id, common_enemy ? "enemigo común" : "interés estratégico");
        } else {
            ctx.diplo->reject_proposal(pr.proposal_id, "confianza insuficiente");
        }
        ++out_actions;

        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "%s %s %s de %s (punt. %d, conf. %d%%).",
                      ctx.nation_name(ctx.nation_id),
                      accept ? "acepta" : "rechaza",
                      proposal_kind_es(pr.kind),
                      ctx.nation_name(pr.from_nation),
                      score, rel.trust);
        decisions.record_direct(ctx.nation_id, ctx.now, "Diplomacia", score, 2,
                                common_enemy ? "Alianzas ante amenaza común" : "Evaluación bilateral", buf);
    }

    if (out_actions >= ctx.config->max_diplomatic_actions_per_eval) return;

    // 2. Si estamos en crisis o en dos frentes, proponer paz / pacto de no agresión.
    if (threats.two_front_risk || (econ_plan.in_crisis && threats.active_war_fronts > 0)) {
        for (std::size_t j = 0; j < n_count; ++j) {
            if (j == ctx.nation_id) continue;
            const auto other = static_cast<std::uint8_t>(j);
            if (ctx.diplo->is_on_cooldown(ctx.nation_id, other, ctx.now)) continue;
            if (ctx.diplo->is_at_war(ctx.nation_id, other)) {
                ctx.diplo->propose_agreement(ctx.nation_id, other, DiplomaticProposalKind::Peace,
                                             "evitar desgaste prolongado");
                ++out_actions;
                char buf[160];
                std::snprintf(buf, sizeof(buf),
                              "%s propone tratado de paz a %s para aliviar presión económica/frentes.",
                              ctx.nation_name(ctx.nation_id), ctx.nation_name(other));
                decisions.record_direct(ctx.nation_id, ctx.now, "Diplomacia", 82, 2,
                                        "Evitar guerras en dos frentes", buf);
                return;
            }
        }
    }

    // 3. Buscar alianza con nación compatible si tenemos amenaza común o inferioridad.
    if (ctx.diplo->count_allies(ctx.nation_id) < 2U) {
        for (std::size_t j = 0; j < n_count; ++j) {
            if (j == ctx.nation_id) continue;
            const auto other = static_cast<std::uint8_t>(j);
            if (ctx.diplo->is_on_cooldown(ctx.nation_id, other, ctx.now)) continue;
            const auto& rel = ctx.diplo->relation(ctx.nation_id, other);
            if (rel.state == DiplomaticState::War || rel.state == DiplomaticState::Alliance) continue;
            const bool common = ctx.diplo->share_common_enemy(ctx.nation_id, other);
            if ((common || (rel.opinion >= 10 && rel.trust >= 55 && weights.diplomacy >= 105)) &&
                ctx.diplo->global_popularity(other) >= 35) {
                const auto kind = (rel.state == DiplomaticState::Neutral)
                                ? DiplomaticProposalKind::NonAggression
                                : DiplomaticProposalKind::Alliance;
                ctx.diplo->propose_agreement(ctx.nation_id, other, kind,
                                             common ? "frente común" : "estabilidad regional");
                ++out_actions;
                char buf[160];
                std::snprintf(buf, sizeof(buf),
                              "%s propone %s a %s por %s.",
                              ctx.nation_name(ctx.nation_id),
                              proposal_kind_es(kind),
                              ctx.nation_name(other),
                              common ? "amenaza común" : "afinidad estratégica");
                decisions.record_direct(ctx.nation_id, ctx.now, "Diplomacia", 74, 2,
                                        "Alianzas ante amenaza común", buf);
                break;
            }
        }
    }

    if (out_actions >= ctx.config->max_diplomatic_actions_per_eval) return;

    // 4. Declarar guerra FORMAL únicamente si existe ventaja clara, solvencia y un solo frente.
    if (threats.active_war_fronts == 0 && !econ_plan.in_crisis && weights.expansion >= 115 && view != nullptr) {
        std::uint8_t best_target = world::kNoNation;
        std::int32_t best_score = -999999;
        std::int32_t best_ratio = 0;
        std::int32_t best_friction = 0;
        for (std::size_t j = 0; j < n_count; ++j) {
            if (j == ctx.nation_id) continue;
            const auto other = static_cast<std::uint8_t>(j);
            if (ctx.diplo->is_on_cooldown(ctx.nation_id, other, ctx.now)) continue;
            const auto& rel = ctx.diplo->relation(ctx.nation_id, other);
            if (rel.state != DiplomaticState::Neutral || rel.shared_borders == 0U) continue;
            if (rel.opinion > -10 && weights.expansion < 145) continue;

            const ForeignNationIntel& fi = view->nations[j];
            const std::int32_t est_en = std::max(8, fi.estimated_total_strength);
            const std::int32_t ratio = (threats.own_total_strength * 100) / est_en;
            if (ratio >= ctx.config->war_min_readiness_pct && ctx.diplo->global_popularity(ctx.nation_id) >= 30) {
                const std::int32_t score = ratio + rel.border_friction * 2 - rel.opinion * 3;
                if (score > best_score) {
                    best_score = score;
                    best_target = other;
                    best_ratio = ratio;
                    best_friction = rel.border_friction;
                }
            }
        }
        if (best_target != world::kNoNation) {
            ctx.diplo->declare_war(ctx.nation_id, best_target, true, "intereses territoriales y ventaja local");
            ++out_actions;
            char buf[160];
            std::snprintf(buf, sizeof(buf),
                          "%s declara guerra formal a %s (ventaja est. %d%%, fricción %d).",
                          ctx.nation_name(ctx.nation_id), ctx.nation_name(best_target),
                          best_ratio, best_friction);
            decisions.record_direct(ctx.nation_id, ctx.now, "Diplomacia", best_ratio / 2, 3,
                                    "Declaración formal y reputación internacional", buf);
            return;
        }
    }
}

// ============================================================================
// IntelligenceAI
// ============================================================================

void IntelligenceAI::execute(
    const AIContext& ctx,
    const PersonalityWeights& weights,
    const EconomicPlan& econ_plan,
    const ThreatReport& threats,
    DecisionEngine& decisions,
    std::int32_t& out_ops) {
    if (ctx.world == nullptr || ctx.intel == nullptr || ctx.diplo == nullptr || econ_plan.in_crisis) return;
    if (ctx.intel->active_ops_count(ctx.nation_id) >= static_cast<std::uint32_t>(ctx.config->max_espionage_ops_active_per_nation)) {
        return;
    }

    const std::uint8_t target = (threats.primary_rival != world::kNoNation)
                              ? threats.primary_rival
                              : ((ctx.nation_id + 1U < ctx.world->nations.size())
                                     ? static_cast<std::uint8_t>(ctx.nation_id + 1U)
                                     : static_cast<std::uint8_t>(0));
    if (target == ctx.nation_id || target >= ctx.world->nations.size()) return;

    const ForeignNationIntel* fi = ctx.intel->foreign_intel(ctx.nation_id, target);
    EspionageOpType chosen = EspionageOpType::MilitaryRecon;
    if (threats.capital_in_danger) {
        chosen = EspionageOpType::CounterIntel;
    } else if (ctx.diplo->is_at_war(ctx.nation_id, target) && weights.opportunism >= 120) {
        chosen = EspionageOpType::Sabotage;
    } else if (fi != nullptr && fi->level != KnowledgeLevel::Unknown && fi->estimated_money == 0) {
        chosen = EspionageOpType::EconomicIntel;
    }

    std::uint16_t target_pid = world::kNoProvince;
    for (const world::Province& p : ctx.world->provinces) {
        if (p.nation_id == target) {
            target_pid = p.id;
            break;
        }
    }

    if (ctx.intel->launch_espionage_op(ctx.nation_id, target, target_pid, chosen).is_ok()) {
        ++out_ops;
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "%s inicia %s sobre %s para reducir incertidumbre estratégica.",
                      ctx.nation_name(ctx.nation_id),
                      espionage_op_es(chosen),
                      ctx.nation_name(target));
        decisions.record_direct(ctx.nation_id, ctx.now, "Inteligencia",
                                68, 3,
                                chosen == EspionageOpType::CounterIntel ? "Contraespionaje en núcleo industrial" : "Reconocimiento antes de comprometer fuerzas",
                                buf);
    }
}

// ============================================================================
// StrategicAI
// ============================================================================

void StrategicAI::evaluate(
    const AIContext& ctx,
    PersonalitySystem& personality,
    GoalManager& goals,
    ThreatAssessment& threats,
    EconomicAI& econ_ai,
    StrategicPlanner& planner,
    DecisionEngine& decisions) {
    if (ctx.doctrine == nullptr) return;

    const EconomicPlan ep = econ_ai.analyze(ctx);
    const ThreatReport tr = threats.evaluate(ctx);
    personality.evolve(ep, tr, ctx.config->enable_personality_drift);
    goals.update_goals(ctx, personality.weights(), ep, tr, *ctx.doctrine);

    // Evaluar alternativas de postura estratégica nacional con puntuación transparente.
    std::vector<DecisionOption> options;
    DecisionOption def_opt;
    def_opt.label = "Consolidación defensiva";
    def_opt.domain = "Estrategia";
    def_opt.base_score = 45 + tr.total_threat_score / 2;
    def_opt.economic_score = ep.in_crisis ? 25 : 5;
    def_opt.personality_mod = (personality.weights().defense - 100) / 3;
    def_opt.doctrine_used = "Defensa en profundidad de la capital";
    def_opt.total_score = def_opt.base_score + def_opt.economic_score + def_opt.personality_mod;
    def_opt.reason_es = std::string(ctx.nation_name(ctx.nation_id)) +
                        " prioriza defensa estratégica por amenaza fronteriza (" +
                        std::to_string(tr.total_threat_score) + "/100).";
    options.push_back(def_opt);

    DecisionOption eco_opt;
    eco_opt.label = "Estabilización económica";
    eco_opt.domain = "Estrategia";
    eco_opt.base_score = ep.in_crisis ? 80 : 38;
    eco_opt.economic_score = ep.deficit_food ? 22 : 8;
    eco_opt.personality_mod = (personality.weights().economy - 100) / 3;
    eco_opt.doctrine_used = "Solvencia antes que reclutamiento";
    eco_opt.total_score = eco_opt.base_score + eco_opt.economic_score + eco_opt.personality_mod;
    eco_opt.reason_es = std::string(ctx.nation_name(ctx.nation_id)) +
                        " prioriza desarrollo y reservas económicas (" + ep.summary + ").";
    options.push_back(eco_opt);

    DecisionOption off_opt;
    off_opt.label = "Preparación ofensiva";
    off_opt.domain = "Estrategia";
    off_opt.base_score = (tr.power_ratio_pct >= 120) ? 68 : 20;
    off_opt.risk_penalty = tr.two_front_risk ? 35 : (ep.in_crisis ? 30 : 0);
    off_opt.personality_mod = (personality.weights().expansion - 100) / 3;
    off_opt.doctrine_used = "Superioridad local y concentración";
    off_opt.total_score = off_opt.base_score + off_opt.personality_mod - off_opt.risk_penalty;
    off_opt.reason_es = std::string(ctx.nation_name(ctx.nation_id)) +
                        " evalúa ofensiva aprovechando ventaja estimada (" +
                        std::to_string(tr.power_ratio_pct) + "%).";
    options.push_back(off_opt);

    decisions.choose_best(ctx.nation_id, ctx.now, options);
    (void)planner;
}

} // namespace engine::ai
