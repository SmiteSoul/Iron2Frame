#include "engine/economy/economy_system.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>

#include "engine/logging/logger.hpp"
#include "engine/platform/platform.hpp"
#include "engine/simulation/simulation_state.hpp"

namespace engine::economy {

namespace {

/// Mezcla determinista de enteros para asignar recursos principales desde la geografía.
std::uint64_t mix_geo_hash(std::uint64_t seed, std::uint32_t a, std::uint32_t b, std::uint32_t c) noexcept {
    std::uint64_t h = seed ^ 0x9E3779B97F4A7C15ULL;
    h = simulation::fnv1a_mix_u64(h, static_cast<std::uint64_t>(a));
    h = simulation::fnv1a_mix_u64(h, static_cast<std::uint64_t>(b));
    h = simulation::fnv1a_mix_u64(h, static_cast<std::uint64_t>(c));
    h ^= (h >> 30U);
    h *= 0xBF58476D1CE4E5B9ULL;
    h ^= (h >> 27U);
    return h;
}

} // namespace

void EconomySystem::reset() noexcept {
    nations_.clear();
    provinces_.clear();
    seen_event_ids_.fill(simulation::kInvalidEventId);
    seen_head_ = 0;
    seen_count_ = 0;
    last_applied_cycle_ = 0;
    next_cycle_number_ = 1;
    next_tx_id_ = 1;
    tx_log_.fill(EconomicTransaction{});
    tx_head_ = 0;
    tx_count_ = 0;
    shortage_log_.fill(ShortageWarning{});
    shortage_head_ = 0;
    shortage_count_ = 0;
    diagnostics_ = EconomyDiagnostics{};
    sim_ = nullptr;
}

ResourceId EconomySystem::assign_primary_resource(
    const world::WorldMap& world,
    const world::Province& province,
    std::uint64_t mean_area) const noexcept {
    // Regla explícita basada exclusivamente en datos geográficos existentes:
    // - La latitud relativa (centro_y / alto) favorece Alimentos en zona sur/templada
    //   y Madera/Carbón en franjas medias/septentrionales.
    // - La costa favorece Madera (astilleros/tala), Alimentos (pesca) o Dinero (comercio fiscal).
    // - El interior amplio favorece Hierro, Carbón y, con menor probabilidad, Petróleo.
    const std::uint32_t lat_pct =
        (world.height > 0)
            ? static_cast<std::uint32_t>((province.center_y * 100.0f) / static_cast<float>(world.height))
            : 50U;
    const std::uint64_t roll =
        mix_geo_hash(world.params.seed, province.id, province.is_coastal ? 1U : 0U, lat_pct) % 100ULL;

    if (province.is_coastal) {
        if (roll < 30ULL) return ResourceId::Food;
        if (roll < 60ULL) return ResourceId::Wood;
        if (roll < 78ULL) return ResourceId::Money;
        if (roll < 90ULL) return ResourceId::Coal;
        if (roll < 96ULL) return ResourceId::Iron;
        return ResourceId::Oil;
    }

    const bool large_area = (mean_area > 0ULL) && (static_cast<std::uint64_t>(province.area_pixels) >= mean_area);
    if (lat_pct >= 58U && roll < 38ULL) {
        return ResourceId::Food;
    }
    if (large_area && roll < 32ULL) {
        return ResourceId::Coal;
    }
    if (roll < 28ULL) return ResourceId::Food;
    if (roll < 50ULL) return ResourceId::Iron;
    if (roll < 72ULL) return ResourceId::Coal;
    if (roll < 86ULL) return ResourceId::Wood;
    if (roll < 96ULL) return ResourceId::Oil;
    return ResourceId::Money;
}

core::Error EconomySystem::initialize(
    const world::WorldMap& world,
    simulation::SimulationManager& sim,
    const EconomyConfig& config) {
    reset();
    config_ = config;
    if (config_.cycle_interval_seconds <= 0) {
        config_.cycle_interval_seconds = simulation::kSecondsPerDay;
    }
    if (config_.max_stock_cap <= 0) {
        config_.max_stock_cap = 1000000000000LL;
    }

    if (world.nations.empty() || world.provinces.empty()) {
        ++diagnostics_.validation_errors;
        return core::Error::make(
            core::ErrorCode::InvalidArgument,
            localization::tr(localization::StringId::ErrEconomyInvalidWorld));
    }

    sim_ = &sim;

    // Registrar (o reemplazar) el subsistema económico en el planificador determinista.
    sim_->scheduler().unregister_subsystem(kEconomySubsystemId);
    sim_->scheduler().register_subsystem(this);

    // Calcular área media provincial (entera) para reglas de modificador geográfico.
    std::uint64_t total_area = 0;
    for (const world::Province& p : world.provinces) {
        total_area += static_cast<std::uint64_t>(p.area_pixels);
    }
    const std::uint64_t mean_area = total_area / static_cast<std::uint64_t>(world.provinces.size());
    const std::uint64_t large_threshold = (mean_area * 115ULL) / 100ULL;

    // Inicializar economías nacionales (las reservas viven SOLO en las naciones).
    nations_.resize(world.nations.size());
    for (std::size_t i = 0; i < world.nations.size(); ++i) {
        NationalEconomy& nat = nations_[i];
        nat.nation_id = world.nations[i].id;
        nat.province_count = 0;
        for (std::size_t r = 0; r < kResourceCount; ++r) {
            const std::int64_t initial = std::clamp<std::int64_t>(
                config_.initial_stock[r], 0, config_.max_stock_cap);
            nat.resources[r].stock = initial;
        }
    }

    // Inicializar aporte productivo territorial de cada provincia.
    provinces_.resize(world.provinces.size());
    for (std::size_t i = 0; i < world.provinces.size(); ++i) {
        const world::Province& wp = world.provinces[i];
        ProvinceEconomy& pe = provinces_[i];
        pe.province_id = wp.id;
        pe.nation_id = wp.nation_id;
        pe.primary_resource = assign_primary_resource(world, wp, mean_area);

        const auto r_idx = static_cast<std::size_t>(pe.primary_resource);
        pe.base_production = std::max<std::int64_t>(0, config_.base_production_by_resource[r_idx]);

        std::int32_t mod_pct = wp.is_coastal ? config_.coastal_modifier_pct : config_.inland_modifier_pct;
        if (static_cast<std::uint64_t>(wp.area_pixels) >= large_threshold) {
            mod_pct += config_.large_area_bonus_pct;
        }
        pe.modifier_pct = std::max<std::int32_t>(0, mod_pct);
        pe.effective_production = (pe.base_production * static_cast<std::int64_t>(pe.modifier_pct)) / 100LL;

        pe.tax_income = config_.base_tax_per_province + (wp.is_coastal ? config_.coastal_tax_bonus : 0);
        if (pe.primary_resource == ResourceId::Money) {
            pe.tax_income += pe.effective_production;
        }

        if (pe.nation_id < nations_.size()) {
            ++nations_[pe.nation_id].province_count;
        }
    }

    recalculate_national_aggregates();
    schedule_next_cycle(sim_->current_time());
    diagnostics_.economy_checksum = compute_checksum();

    ENGINE_LOG_INFO(
        "econ",
        "Sistema económico inicializado | naciones=%zu | provincias=%zu | ciclo=%llds | próximo_ev=%llu",
        nations_.size(),
        provinces_.size(),
        static_cast<long long>(config_.cycle_interval_seconds),
        static_cast<unsigned long long>(diagnostics_.next_cycle_event_id));
    return core::Error::ok();
}

core::Error EconomySystem::initialize_with_provinces(
    const world::WorldMap& world,
    simulation::SimulationManager& sim,
    const EconomyConfig& config,
    const std::vector<ProvinceEconomy>& province_overrides) {
    reset();
    config_ = config;
    if (config_.cycle_interval_seconds <= 0) {
        config_.cycle_interval_seconds = simulation::kSecondsPerDay;
    }
    if (config_.max_stock_cap <= 0) {
        config_.max_stock_cap = 1000000000000LL;
    }

    if (world.nations.empty() || world.provinces.empty() ||
        province_overrides.size() != world.provinces.size()) {
        ++diagnostics_.validation_errors;
        return core::Error::make(
            core::ErrorCode::InvalidArgument,
            localization::tr(localization::StringId::ErrEconomyInvalidWorld));
    }

    sim_ = &sim;
    sim_->scheduler().unregister_subsystem(kEconomySubsystemId);
    sim_->scheduler().register_subsystem(this);

    nations_.resize(world.nations.size());
    for (std::size_t i = 0; i < world.nations.size(); ++i) {
        NationalEconomy& nat = nations_[i];
        nat.nation_id = world.nations[i].id;
        nat.province_count = 0;
        for (std::size_t r = 0; r < kResourceCount; ++r) {
            nat.resources[r].stock = std::clamp<std::int64_t>(
                config_.initial_stock[r], 0, config_.max_stock_cap);
        }
    }

    provinces_ = province_overrides;
    for (ProvinceEconomy& pe : provinces_) {
        pe.base_production = std::max<std::int64_t>(0, pe.base_production);
        pe.modifier_pct = std::max<std::int32_t>(0, pe.modifier_pct);
        pe.effective_production = std::max<std::int64_t>(
            0, (pe.base_production * static_cast<std::int64_t>(pe.modifier_pct)) / 100LL);
        pe.tax_income = std::max<std::int64_t>(0, pe.tax_income);
        if (pe.nation_id < nations_.size()) {
            ++nations_[pe.nation_id].province_count;
        }
    }

    recalculate_national_aggregates();
    schedule_next_cycle(sim_->current_time());
    diagnostics_.economy_checksum = compute_checksum();

    ENGINE_LOG_INFO(
        "econ",
        "Economía real inicializada | naciones=%zu | regiones=%zu | ciclo=%llds | próximo_ev=%llu",
        nations_.size(),
        provinces_.size(),
        static_cast<long long>(config_.cycle_interval_seconds),
        static_cast<unsigned long long>(diagnostics_.next_cycle_event_id));
    return core::Error::ok();
}

void EconomySystem::recalculate_national_aggregates() noexcept {
    for (NationalEconomy& nat : nations_) {
        nat.province_count = 0;
        nat.income = 0;
        nat.expenses = 0;
        nat.balance = 0;
        for (std::size_t r = 0; r < kResourceCount; ++r) {
            nat.resources[r].production = 0;
            nat.resources[r].consumption = 0;
            nat.resources[r].net_variation = 0;
        }
    }

    for (const ProvinceEconomy& pe : provinces_) {
        if (pe.nation_id >= nations_.size()) {
            continue;
        }
        NationalEconomy& nat = nations_[pe.nation_id];
        ++nat.province_count;
        nat.income += pe.tax_income;
        if (pe.primary_resource != ResourceId::Money) {
            const auto r_idx = static_cast<std::size_t>(pe.primary_resource);
            nat.resources[r_idx].production += pe.effective_production;
        }
    }

    for (NationalEconomy& nat : nations_) {
        const auto provs = static_cast<std::int64_t>(nat.province_count);
        for (std::size_t r = 0; r < kResourceCount; ++r) {
            if (r == static_cast<std::size_t>(ResourceId::Money)) {
                continue;
            }
            const std::int64_t base_cons = config_.base_consumption_per_province[r] * provs;
            const std::int64_t mil_cons = std::max<std::int64_t>(0, nat.military_upkeep[r]);
            nat.resources[r].consumption = base_cons + mil_cons;
            nat.resources[r].net_variation = nat.resources[r].production - nat.resources[r].consumption;
        }

        const std::int64_t mil_money = std::max<std::int64_t>(
            0, nat.military_upkeep[static_cast<std::size_t>(ResourceId::Money)]);
        nat.expenses = config_.base_admin_expense_per_province * provs + mil_money;
        nat.balance = nat.income - nat.expenses;

        ResourceLedger& money = nat.resources[static_cast<std::size_t>(ResourceId::Money)];
        money.production = nat.income;
        money.consumption = nat.expenses;
        money.net_variation = nat.balance;
    }
}

bool EconomySystem::set_province_modifier_pct(std::uint16_t province_id, std::int32_t modifier_pct) noexcept {
    if (province_id >= provinces_.size() || modifier_pct < 0 || modifier_pct > 1000) {
        return false;
    }
    ProvinceEconomy& pe = provinces_[province_id];
    pe.modifier_pct = modifier_pct;
    pe.effective_production = (pe.base_production * static_cast<std::int64_t>(pe.modifier_pct)) / 100LL;
    recalculate_national_aggregates();
    diagnostics_.economy_checksum = compute_checksum();
    return true;
}

bool EconomySystem::set_nation_stock_safe(
    std::uint8_t nation_id,
    ResourceId resource,
    std::int64_t new_stock) noexcept {
    if (nation_id >= nations_.size() || static_cast<std::size_t>(resource) >= kResourceCount) {
        return false;
    }
    nations_[nation_id].resources[static_cast<std::size_t>(resource)].stock =
        std::clamp<std::int64_t>(new_stock, 0, config_.max_stock_cap);
    diagnostics_.economy_checksum = compute_checksum();
    return true;
}

bool EconomySystem::can_afford(
    std::uint8_t nation_id,
    const std::array<std::int64_t, kResourceCount>& cost) const noexcept {
    if (nation_id >= nations_.size()) {
        return false;
    }
    const NationalEconomy& nat = nations_[nation_id];
    for (std::size_t r = 0; r < kResourceCount; ++r) {
        if (cost[r] < 0) {
            return false;
        }
        if (nat.resources[r].stock < cost[r]) {
            return false;
        }
    }
    return true;
}

bool EconomySystem::spend_resources(
    std::uint8_t nation_id,
    const std::array<std::int64_t, kResourceCount>& cost,
    simulation::WorldTime world_time,
    simulation::EventId event_id,
    TransactionKind kind) noexcept {
    if (!can_afford(nation_id, cost)) {
        return false;
    }
    NationalEconomy& nat = nations_[nation_id];
    for (std::size_t r = 0; r < kResourceCount; ++r) {
        if (cost[r] <= 0) {
            continue;
        }
        nat.resources[r].stock -= cost[r];
        record_transaction(
            event_id,
            world_time,
            nation_id,
            static_cast<ResourceId>(r),
            -cost[r],
            nat.resources[r].stock,
            kind,
            false);
    }
    diagnostics_.economy_checksum = compute_checksum();
    return true;
}

bool EconomySystem::set_military_upkeep(
    std::uint8_t nation_id,
    const std::array<std::int64_t, kResourceCount>& upkeep) noexcept {
    if (nation_id >= nations_.size()) {
        return false;
    }
    for (std::size_t r = 0; r < kResourceCount; ++r) {
        nations_[nation_id].military_upkeep[r] = std::max<std::int64_t>(0, upkeep[r]);
    }
    recalculate_national_aggregates();
    diagnostics_.economy_checksum = compute_checksum();
    return true;
}

bool EconomySystem::transfer_province_owner(
    std::uint16_t province_id,
    std::uint8_t new_nation_id,
    simulation::WorldTime world_time) noexcept {
    if (province_id >= provinces_.size() || new_nation_id >= nations_.size()) {
        return false;
    }
    ProvinceEconomy& pe = provinces_[province_id];
    if (pe.nation_id == new_nation_id) {
        return true;
    }
    pe.nation_id = new_nation_id;
    recalculate_national_aggregates();
    record_transaction(
        simulation::kInvalidEventId,
        world_time,
        new_nation_id,
        pe.primary_resource,
        pe.effective_production,
        nations_[new_nation_id].resources[static_cast<std::size_t>(pe.primary_resource)].stock,
        TransactionKind::ProvinceTransfer,
        false);
    diagnostics_.economy_checksum = compute_checksum();
    return true;
}

bool EconomySystem::is_duplicate_event(simulation::EventId event_id, std::uint64_t cycle_id) const noexcept {
    if (cycle_id != 0ULL && cycle_id <= last_applied_cycle_) {
        return true;
    }
    if (event_id == simulation::kInvalidEventId) {
        return false;
    }
    for (std::size_t i = 0; i < seen_count_; ++i) {
        if (seen_event_ids_[i] == event_id) {
            return true;
        }
    }
    return false;
}

void EconomySystem::mark_event_processed(simulation::EventId event_id, std::uint64_t cycle_id) noexcept {
    if (cycle_id > last_applied_cycle_) {
        last_applied_cycle_ = cycle_id;
    }
    if (event_id != simulation::kInvalidEventId) {
        seen_event_ids_[seen_head_] = event_id;
        seen_head_ = (seen_head_ + 1U) % kRecentEventIdGuardCapacity;
        if (seen_count_ < kRecentEventIdGuardCapacity) {
            ++seen_count_;
        }
    }
}

void EconomySystem::schedule_next_cycle(simulation::WorldTime from_time) {
    if (sim_ == nullptr) {
        return;
    }
    const std::int64_t interval = config_.cycle_interval_seconds;
    const simulation::WorldTime next_time = ((from_time / interval) + 1) * interval;
    const std::uint64_t cycle_id = next_cycle_number_++;

    const simulation::EventId id = sim_->schedule_event(
        next_time,
        kEconomyCycleEventType,
        kEconomySubsystemId,
        15, // Prioridad media-alta: antes de marcadores informativos de calendario
        cycle_id,
        interval,
        localization::tr(localization::StringId::EventEconomyCycle));

    diagnostics_.next_cycle_event_id = id;
    diagnostics_.next_cycle_time = next_time;
}

std::int64_t EconomySystem::safe_add_stock(
    std::int64_t base,
    std::int64_t delta,
    bool& out_overflow,
    bool& out_underflow,
    std::int64_t& out_deficit) const noexcept {
    out_overflow = false;
    out_underflow = false;
    out_deficit = 0;

    if (delta >= 0) {
        if (base > config_.max_stock_cap - delta) {
            out_overflow = true;
            return config_.max_stock_cap;
        }
        return base + delta;
    }

    // delta < 0: comprobar subdesbordamiento sin provocar UB en int64_t.
    const std::int64_t loss = (delta == std::numeric_limits<std::int64_t>::min())
        ? config_.max_stock_cap
        : -delta;
    if (loss > base) {
        out_underflow = true;
        out_deficit = loss - base;
        return 0;
    }
    return base - loss;
}

void EconomySystem::record_transaction(
    simulation::EventId event_id,
    simulation::WorldTime world_time,
    std::uint8_t nation_id,
    ResourceId resource,
    std::int64_t delta,
    std::int64_t resulting_stock,
    TransactionKind kind,
    bool error_flag) noexcept {
    EconomicTransaction& slot = tx_log_[tx_head_];
    slot.tx_id = next_tx_id_++;
    slot.event_id = event_id;
    slot.world_time = world_time;
    slot.nation_id = nation_id;
    slot.resource = resource;
    slot.delta = delta;
    slot.resulting_stock = resulting_stock;
    slot.kind = kind;
    slot.error_flag = error_flag;

    tx_head_ = (tx_head_ + 1U) % kTransactionLogCapacity;
    if (tx_count_ < kTransactionLogCapacity) {
        ++tx_count_;
    }
    ++diagnostics_.transactions_recorded;
}

void EconomySystem::record_shortage(
    std::uint64_t cycle_number,
    simulation::WorldTime world_time,
    std::uint8_t nation_id,
    ResourceId resource,
    std::int64_t deficit) noexcept {
    ShortageWarning& slot = shortage_log_[shortage_head_];
    slot.cycle_number = cycle_number;
    slot.world_time = world_time;
    slot.nation_id = nation_id;
    slot.resource = resource;
    slot.deficit = deficit;

    shortage_head_ = (shortage_head_ + 1U) % kShortageLogCapacity;
    if (shortage_count_ < kShortageLogCapacity) {
        ++shortage_count_;
    }
    ++diagnostics_.shortage_events;
}

void EconomySystem::apply_cycle(
    simulation::EventId event_id,
    std::uint64_t cycle_id,
    simulation::WorldTime world_time) {
    const std::uint64_t t_start_ns = platform::get_monotonic_time_ns();

    // Garantizar que las sumas agregadas estén al día antes de aplicar el ciclo.
    recalculate_national_aggregates();

    for (NationalEconomy& nat : nations_) {
        EconomyHistoryEntry entry = {};
        entry.cycle_number = cycle_id;
        entry.world_time = world_time;
        entry.balance = nat.balance;
        entry.had_shortage = false;
        nat.any_shortage = false;

        for (std::size_t r = 0; r < kResourceCount; ++r) {
            ResourceLedger& ledger = nat.resources[r];
            const auto rid = static_cast<ResourceId>(r);
            const std::int64_t prev_stock = ledger.stock;
            ledger.last_deficit = 0;

            bool overflow = false;
            bool underflow = false;
            std::int64_t deficit = 0;

            // 1) Aplicar producción / ingresos de forma segura.
            std::int64_t after_prod = safe_add_stock(prev_stock, ledger.production, overflow, underflow, deficit);
            if (overflow) {
                ++diagnostics_.overflows_blocked;
                record_transaction(
                    event_id, world_time, nat.nation_id, rid,
                    ledger.production, after_prod, TransactionKind::OverflowBlocked, true);
                ENGINE_LOG_WARN(
                    "econ",
                    "Desbordamiento prevenido | nación=%u | recurso=%s | tope=%lld",
                    static_cast<unsigned int>(nat.nation_id),
                    resource_name_es(rid),
                    static_cast<long long>(config_.max_stock_cap));
            } else if (ledger.production > 0) {
                record_transaction(
                    event_id, world_time, nat.nation_id, rid,
                    ledger.production, after_prod,
                    (rid == ResourceId::Money) ? TransactionKind::Income : TransactionKind::Production,
                    false);
            }

            // 2) Aplicar consumo / gastos y detectar escasez real (sin negativos).
            const std::int64_t after_cons = safe_add_stock(after_prod, -ledger.consumption, overflow, underflow, deficit);
            if (underflow) {
                nat.any_shortage = true;
                entry.had_shortage = true;
                ++ledger.shortage_count;
                ledger.last_deficit = deficit;
                record_shortage(cycle_id, world_time, nat.nation_id, rid, deficit);
                record_transaction(
                    event_id, world_time, nat.nation_id, rid,
                    -deficit, after_cons, TransactionKind::ShortageClamp, true);
                ENGINE_LOG_WARN(
                    "econ",
                    "Escasez detectada | ciclo=%llu | nación=%u | recurso=%s | déficit=%lld %s",
                    static_cast<unsigned long long>(cycle_id),
                    static_cast<unsigned int>(nat.nation_id),
                    resource_name_es(rid),
                    static_cast<long long>(deficit),
                    resource_unit_es(rid));
            } else if (ledger.consumption > 0) {
                record_transaction(
                    event_id, world_time, nat.nation_id, rid,
                    -ledger.consumption, after_cons,
                    (rid == ResourceId::Money) ? TransactionKind::Expense : TransactionKind::Consumption,
                    false);
            }

            ledger.stock = after_cons;
            ledger.net_variation = ledger.stock - prev_stock;
            entry.net[r] = ledger.net_variation;
        }

        nat.push_history(entry);
    }

    ++diagnostics_.cycles_processed;
    diagnostics_.economy_checksum = compute_checksum();
    const std::uint64_t elapsed_ns = platform::get_monotonic_time_ns() - t_start_ns;
    diagnostics_.last_cycle_us = elapsed_ns / 1000ULL;
}

void EconomySystem::on_simulation_event(
    const simulation::SimulationEvent& event,
    const simulation::SimulationTick& tick) {
    if (event.type != kEconomyCycleEventType) {
        return;
    }

    const std::uint64_t cycle_id = event.payload_a;
    if (is_duplicate_event(event.id, cycle_id)) {
        ++diagnostics_.duplicates_blocked;
        record_transaction(
            event.id, tick.world_time, 0, ResourceId::Money,
            0, 0, TransactionKind::DuplicateBlocked, true);
        ENGINE_LOG_WARN(
            "econ",
            "Transacción económica duplicada bloqueada | evento=%llu | ciclo=%llu",
            static_cast<unsigned long long>(event.id),
            static_cast<unsigned long long>(cycle_id));
        return;
    }

    mark_event_processed(event.id, cycle_id);
    apply_cycle(event.id, cycle_id, tick.world_time);
    schedule_next_cycle(tick.world_time);
}

const NationalEconomy* EconomySystem::nation_economy(std::uint8_t nation_id) const noexcept {
    if (nation_id >= nations_.size()) {
        return nullptr;
    }
    return &nations_[nation_id];
}

const ProvinceEconomy* EconomySystem::province_economy(std::uint16_t province_id) const noexcept {
    if (province_id >= provinces_.size()) {
        return nullptr;
    }
    return &provinces_[province_id];
}

const EconomicTransaction* EconomySystem::recent_transaction(std::size_t reverse_index) const noexcept {
    if (reverse_index >= tx_count_) {
        return nullptr;
    }
    const std::size_t idx =
        (tx_head_ + kTransactionLogCapacity - 1U - reverse_index) % kTransactionLogCapacity;
    return &tx_log_[idx];
}

const ShortageWarning* EconomySystem::recent_shortage(std::size_t reverse_index) const noexcept {
    if (reverse_index >= shortage_count_) {
        return nullptr;
    }
    const std::size_t idx =
        (shortage_head_ + kShortageLogCapacity - 1U - reverse_index) % kShortageLogCapacity;
    return &shortage_log_[idx];
}

std::uint64_t EconomySystem::compute_checksum() const noexcept {
    std::uint64_t h = simulation::kFnvOffsetBasis64;
    for (const NationalEconomy& nat : nations_) {
        h = simulation::fnv1a_mix_u64(h, static_cast<std::uint64_t>(nat.nation_id));
        h = simulation::fnv1a_mix_u64(h, static_cast<std::uint64_t>(nat.balance));
        for (std::size_t r = 0; r < kResourceCount; ++r) {
            h = simulation::fnv1a_mix_u64(h, static_cast<std::uint64_t>(nat.resources[r].stock));
            h = simulation::fnv1a_mix_u64(h, static_cast<std::uint64_t>(nat.resources[r].net_variation));
        }
    }
    return h;
}

} // namespace engine::economy
