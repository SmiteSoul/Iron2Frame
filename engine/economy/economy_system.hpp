#ifndef ENGINE_ECONOMY_ECONOMY_SYSTEM_HPP
#define ENGINE_ECONOMY_ECONOMY_SYSTEM_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "engine/core/error.hpp"
#include "engine/economy/economy_types.hpp"
#include "engine/simulation/simulation_manager.hpp"
#include "engine/world/world_types.hpp"

namespace engine::economy {

/// Sistema económico determinista basado en eventos discretos e integrado con
/// SimulationManager. Ejecuta producción, consumo, ingresos, gastos y control
/// de escasez únicamente cuando se dispara un evento económico programado.
class EconomySystem final : public simulation::ISimulationSubsystem {
public:
    EconomySystem() = default;

    std::uint16_t subsystem_id() const noexcept override { return kEconomySubsystemId; }
    const char* subsystem_name() const noexcept override {
        return localization::tr(localization::StringId::LabelEconomy);
    }

    /// Inicializa la economía nacional y provincial a partir de los datos
    /// geográficos existentes (sin modificar el generador procedural) y programa
    /// el primer evento económico periódico en el SimulationManager.
    core::Error initialize(
        const world::WorldMap& world,
        simulation::SimulationManager& sim,
        const EconomyConfig& config = EconomyConfig{});

    /// Variante para escenarios reales con asignaciones productivas ya derivadas
    /// desde datos geográficos verificados y reglas configurables de conversión.
    core::Error initialize_with_provinces(
        const world::WorldMap& world,
        simulation::SimulationManager& sim,
        const EconomyConfig& config,
        const std::vector<ProvinceEconomy>& province_overrides);

    /// Permite desacoplar/limpiar el estado antes de reinicializar un mundo.
    void reset() noexcept;

    /// Despachado exclusivamente por SimulationScheduler al dispararse un evento.
    void on_simulation_event(
        const simulation::SimulationEvent& event,
        const simulation::SimulationTick& tick) override;

    // --- Consultas de solo lectura ---
    std::size_t nation_count() const noexcept { return nations_.size(); }
    const NationalEconomy* nation_economy(std::uint8_t nation_id) const noexcept;
    const ProvinceEconomy* province_economy(std::uint16_t province_id) const noexcept;
    const EconomyConfig& config() const noexcept { return config_; }
    const EconomyDiagnostics& diagnostics() const noexcept { return diagnostics_; }

    /// Devuelve transacciones recientes en orden inverso (0 = más reciente).
    const EconomicTransaction* recent_transaction(std::size_t reverse_index) const noexcept;
    std::size_t transaction_log_count() const noexcept { return tx_count_; }

    /// Devuelve advertencias de escasez recientes en orden inverso (0 = más reciente).
    const ShortageWarning* recent_shortage(std::size_t reverse_index) const noexcept;
    std::size_t shortage_log_count() const noexcept { return shortage_count_; }

    /// Recalcula producción, consumo, ingresos, gastos y balance agregando provincias.
    void recalculate_national_aggregates() noexcept;

    /// Permite ajustar el modificador entero (%) de una provincia y recalcular totales.
    bool set_province_modifier_pct(std::uint16_t province_id, std::int32_t modifier_pct) noexcept;

    /// Ajusta de forma segura la reserva de un recurso (útil para pruebas de escasez/integridad).
    bool set_nation_stock_safe(std::uint8_t nation_id, ResourceId resource, std::int64_t new_stock) noexcept;

    /// Comprueba si una nación dispone de todos los recursos solicitados sin gastar nada.
    bool can_afford(
        std::uint8_t nation_id,
        const std::array<std::int64_t, kResourceCount>& cost) const noexcept;

    /// Descuenta de forma atómica los recursos solicitados (falla si falta alguno).
    bool spend_resources(
        std::uint8_t nation_id,
        const std::array<std::int64_t, kResourceCount>& cost,
        simulation::WorldTime world_time,
        simulation::EventId event_id = simulation::kInvalidEventId,
        TransactionKind kind = TransactionKind::MilitaryPurchase) noexcept;

    /// Actualiza el mantenimiento militar periódico de una nación y recalcula agregados.
    bool set_military_upkeep(
        std::uint8_t nation_id,
        const std::array<std::int64_t, kResourceCount>& upkeep) noexcept;

    /// Transfiere la propiedad económica de una provincia al nuevo propietario y recalcula totales.
    bool transfer_province_owner(
        std::uint16_t province_id,
        std::uint8_t new_nation_id,
        simulation::WorldTime world_time = 0) noexcept;

    /// Calcula el valor checksum FNV-1a 64 bits del estado económico actual.
    std::uint64_t compute_checksum() const noexcept;

private:
    ResourceId assign_primary_resource(
        const world::WorldMap& world,
        const world::Province& province,
        std::uint64_t mean_area) const noexcept;

    bool is_duplicate_event(simulation::EventId event_id, std::uint64_t cycle_id) const noexcept;
    void mark_event_processed(simulation::EventId event_id, std::uint64_t cycle_id) noexcept;
    void schedule_next_cycle(simulation::WorldTime from_time);
    void apply_cycle(simulation::EventId event_id, std::uint64_t cycle_id, simulation::WorldTime world_time);

    void record_transaction(
        simulation::EventId event_id,
        simulation::WorldTime world_time,
        std::uint8_t nation_id,
        ResourceId resource,
        std::int64_t delta,
        std::int64_t resulting_stock,
        TransactionKind kind,
        bool error_flag) noexcept;

    void record_shortage(
        std::uint64_t cycle_number,
        simulation::WorldTime world_time,
        std::uint8_t nation_id,
        ResourceId resource,
        std::int64_t deficit) noexcept;

    std::int64_t safe_add_stock(
        std::int64_t base,
        std::int64_t delta,
        bool& out_overflow,
        bool& out_underflow,
        std::int64_t& out_deficit) const noexcept;

    EconomyConfig config_ = {};
    simulation::SimulationManager* sim_ = nullptr;
    std::vector<NationalEconomy> nations_;
    std::vector<ProvinceEconomy> provinces_;

    // Protección antiduplicación (ring buffer de IDs recientes + último ciclo aplicado).
    std::array<simulation::EventId, kRecentEventIdGuardCapacity> seen_event_ids_ = {};
    std::size_t seen_head_ = 0;
    std::size_t seen_count_ = 0;
    std::uint64_t last_applied_cycle_ = 0;
    std::uint64_t next_cycle_number_ = 1;
    std::uint64_t next_tx_id_ = 1;

    // Registros circulares compactos de diagnóstico real.
    std::array<EconomicTransaction, kTransactionLogCapacity> tx_log_ = {};
    std::size_t tx_head_ = 0;
    std::size_t tx_count_ = 0;

    std::array<ShortageWarning, kShortageLogCapacity> shortage_log_ = {};
    std::size_t shortage_head_ = 0;
    std::size_t shortage_count_ = 0;

    EconomyDiagnostics diagnostics_ = {};
};

} // namespace engine::economy

#endif // ENGINE_ECONOMY_ECONOMY_SYSTEM_HPP
