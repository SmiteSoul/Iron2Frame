#ifndef ENGINE_ECONOMY_ECONOMY_TYPES_HPP
#define ENGINE_ECONOMY_ECONOMY_TYPES_HPP

#include <array>
#include <cstddef>
#include <cstdint>

#include "engine/localization/localization.hpp"
#include "engine/simulation/simulation_event.hpp"
#include "engine/simulation/world_clock.hpp"

namespace engine::economy {

/// Identificador único del subsistema económico dentro de SimulationScheduler.
constexpr std::uint16_t kEconomySubsystemId = 200U;

/// Tipo de evento discreto para el ciclo económico periódico.
constexpr simulation::EventType kEconomyCycleEventType =
    static_cast<simulation::EventType>(static_cast<std::uint16_t>(simulation::EventType::CustomStart) + 1U);

/// Número fijo de recursos económicos iniciales.
constexpr std::size_t kResourceCount = 6U;

/// Capacidad del historial económico circular por nación (sin asignaciones frecuentes).
constexpr std::size_t kEconomyHistoryCapacity = 16U;

/// Capacidad del registro circular de transacciones y advertencias de escasez.
constexpr std::size_t kTransactionLogCapacity = 48U;
constexpr std::size_t kShortageLogCapacity = 24U;
constexpr std::size_t kRecentEventIdGuardCapacity = 32U;

/// Identificadores de los seis recursos económicos iniciales.
enum class ResourceId : std::uint8_t {
    Food = 0,  // Alimentos
    Wood = 1,  // Madera
    Iron = 2,  // Hierro
    Coal = 3,  // Carbón
    Oil = 4,   // Petróleo
    Money = 5  // Dinero
};

/// Metadatos estáticos de un recurso (nombre en español vía localización y unidad).
struct ResourceMetadata {
    ResourceId id = ResourceId::Food;
    localization::StringId name_id = localization::StringId::ResFood;
    localization::StringId unit_id = localization::StringId::UnitTon;
    const char* short_code = "ALI";
};

inline const ResourceMetadata& get_resource_metadata(ResourceId id) noexcept {
    static constexpr ResourceMetadata kMeta[kResourceCount] = {
        {ResourceId::Food,  localization::StringId::ResFood,  localization::StringId::UnitTon,      "ALI"},
        {ResourceId::Wood,  localization::StringId::ResWood,  localization::StringId::UnitTon,      "MAD"},
        {ResourceId::Iron,  localization::StringId::ResIron,  localization::StringId::UnitTon,      "HIE"},
        {ResourceId::Coal,  localization::StringId::ResCoal,  localization::StringId::UnitTon,      "CAR"},
        {ResourceId::Oil,   localization::StringId::ResOil,   localization::StringId::UnitBarrel,   "PET"},
        {ResourceId::Money, localization::StringId::ResMoney, localization::StringId::UnitCurrency, "DIN"},
    };
    const auto idx = static_cast<std::size_t>(id);
    return (idx < kResourceCount) ? kMeta[idx] : kMeta[0];
}

inline const char* resource_name_es(ResourceId id) noexcept {
    return localization::tr(get_resource_metadata(id).name_id);
}

inline const char* resource_unit_es(ResourceId id) noexcept {
    return localization::tr(get_resource_metadata(id).unit_id);
}

/// Estado contable entero de un recurso dentro de una nación.
/// Evita punto flotante para garantizar exactitud y determinismo multiplataforma.
struct ResourceLedger {
    std::int64_t stock = 0;           // Cantidad disponible actual (>= 0)
    std::int64_t production = 0;      // Producción efectiva por ciclo
    std::int64_t consumption = 0;     // Consumo previsto por ciclo
    std::int64_t net_variation = 0;   // Variación neta real del ciclo (prod - cons o ingresos - gastos)
    std::uint32_t shortage_count = 0; // Cantidad acumulada de ciclos en escasez
    std::int64_t last_deficit = 0;    // Déficit exacto del último ciclo (0 si no hubo)
};

/// Producción territorial asociada a una provincia existente del mapa procedural.
/// No duplica reservas nacionales; únicamente aporta producción a su nación.
struct ProvinceEconomy {
    std::uint16_t province_id = 0;
    std::uint8_t nation_id = 0;
    ResourceId primary_resource = ResourceId::Food;
    std::int64_t base_production = 0;
    std::int32_t modifier_pct = 100;      // Porcentaje entero (100 = 1.00x)
    std::int64_t effective_production = 0;
    std::int64_t tax_income = 0;          // Aporte fiscal entero (Dinero) por ciclo
};

/// Registro histórico compacto de un ciclo económico para una nación.
struct EconomyHistoryEntry {
    std::uint64_t cycle_number = 0;
    simulation::WorldTime world_time = 0;
    std::int64_t balance = 0;
    std::int64_t net[kResourceCount] = {};
    bool had_shortage = false;
};

/// Economía completa perteneciente a una nación.
struct NationalEconomy {
    std::uint8_t nation_id = 0;
    std::uint16_t province_count = 0;
    std::array<ResourceLedger, kResourceCount> resources = {};

    std::int64_t income = 0;    // Ingresos monetarios totales por ciclo
    std::int64_t expenses = 0;  // Gastos monetarios totales por ciclo (admin + militar)
    std::int64_t balance = 0;   // Balance económico (ingresos - gastos)
    bool any_shortage = false;

    /// Mantenimiento militar diario por recurso (gestionado por MilitarySystem).
    std::array<std::int64_t, kResourceCount> military_upkeep = {};

    std::array<EconomyHistoryEntry, kEconomyHistoryCapacity> history = {};
    std::size_t history_count = 0;
    std::size_t history_head = 0;

    void push_history(const EconomyHistoryEntry& entry) noexcept {
        history[history_head] = entry;
        history_head = (history_head + 1U) % kEconomyHistoryCapacity;
        if (history_count < kEconomyHistoryCapacity) {
            ++history_count;
        }
    }

    /// Devuelve la entrada histórica en orden inverso (0 = ciclo más reciente).
    const EconomyHistoryEntry* history_at(std::size_t reverse_index) const noexcept {
        if (reverse_index >= history_count) {
            return nullptr;
        }
        const std::size_t idx =
            (history_head + kEconomyHistoryCapacity - 1U - reverse_index) %
            kEconomyHistoryCapacity;
        return &history[idx];
    }
};

/// Tipos de operaciones registradas en el libro contable de diagnóstico.
enum class TransactionKind : std::uint8_t {
    Production = 0,
    Consumption = 1,
    Income = 2,
    Expense = 3,
    ShortageClamp = 4,
    DuplicateBlocked = 5,
    OverflowBlocked = 6,
    MilitaryPurchase = 7,
    ProvinceTransfer = 8
};

inline const char* transaction_kind_es(TransactionKind kind) noexcept {
    switch (kind) {
        case TransactionKind::Production:       return "PRODUCCIÓN";
        case TransactionKind::Consumption:      return "CONSUMO";
        case TransactionKind::Income:           return "INGRESO";
        case TransactionKind::Expense:          return "GASTO";
        case TransactionKind::ShortageClamp:    return "ESCASEZ";
        case TransactionKind::DuplicateBlocked: return "DUPLICADO";
        case TransactionKind::OverflowBlocked:  return "DESBORDE";
        case TransactionKind::MilitaryPurchase: return "MILITAR";
        case TransactionKind::ProvinceTransfer: return "OCUPACIÓN";
        default:                                return "OTRO";
    }
}

/// Entrada compacta del registro real de transacciones económicas.
struct EconomicTransaction {
    std::uint64_t tx_id = 0;
    simulation::EventId event_id = 0;
    simulation::WorldTime world_time = 0;
    std::uint8_t nation_id = 0;
    ResourceId resource = ResourceId::Food;
    std::int64_t delta = 0;
    std::int64_t resulting_stock = 0;
    TransactionKind kind = TransactionKind::Production;
    bool error_flag = false;
};

/// Advertencia real generada cuando una nación no cubre su consumo de un recurso.
struct ShortageWarning {
    std::uint64_t cycle_number = 0;
    simulation::WorldTime world_time = 0;
    std::uint8_t nation_id = 0;
    ResourceId resource = ResourceId::Food;
    std::int64_t deficit = 0;
};

/// Estadísticas reales de rendimiento e integridad del sistema económico.
struct EconomyDiagnostics {
    std::uint64_t cycles_processed = 0;
    std::uint64_t transactions_recorded = 0;
    std::uint64_t duplicates_blocked = 0;
    std::uint64_t overflows_blocked = 0;
    std::uint64_t shortage_events = 0;
    std::uint64_t validation_errors = 0;
    std::uint64_t last_cycle_us = 0;
    simulation::EventId next_cycle_event_id = simulation::kInvalidEventId;
    simulation::WorldTime next_cycle_time = 0;
    std::uint64_t economy_checksum = 0;
};

/// Reglas económicas explícitas y configurables (sin valores mágicos dispersos).
struct EconomyConfig {
    /// Intervalo entre ciclos económicos programados (por defecto, 1 día mundial).
    std::int64_t cycle_interval_seconds = simulation::kSecondsPerDay;

    /// Reservas iniciales por nación para cada recurso.
    std::array<std::int64_t, kResourceCount> initial_stock = {
        300, // Alimentos (TON)
        220, // Madera (TON)
        140, // Hierro (TON)
        160, // Carbón (TON)
        25,  // Petróleo (BAR)
        500  // Dinero ($)
    };

    /// Producción base por provincia cuando ese recurso es su producción principal.
    std::array<std::int64_t, kResourceCount> base_production_by_resource = {
        24, // Alimentos
        18, // Madera
        12, // Hierro
        14, // Carbón
        8,  // Petróleo
        16  // Dinero (aporte comercial extra)
    };

    /// Consumo base por provincia y ciclo (Dinero se gestiona mediante gastos fiscales).
    std::array<std::int64_t, kResourceCount> base_consumption_per_province = {
        4, // Alimentos
        2, // Madera
        1, // Hierro
        2, // Carbón
        1, // Petróleo
        0  // Dinero (usa base_admin_expense_per_province)
    };

    /// Parámetros fiscales enteros por provincia y ciclo.
    std::int64_t base_tax_per_province = 18;
    std::int64_t coastal_tax_bonus = 6;
    std::int64_t base_admin_expense_per_province = 16;

    /// Modificadores enteros de producción según geografía (100 = 100%).
    std::int32_t coastal_modifier_pct = 110;
    std::int32_t inland_modifier_pct = 100;
    std::int32_t large_area_bonus_pct = 15; // Bono si área >= 115% de la media provincial

    /// Tope superior seguro para evitar desbordamiento numérico int64_t.
    std::int64_t max_stock_cap = 1000000000000LL;
};

} // namespace engine::economy

#endif // ENGINE_ECONOMY_ECONOMY_TYPES_HPP
