#include "engine/localization/localization.hpp"

#include <cstddef>

namespace engine::localization {

namespace {

Locale g_active_locale = Locale::Spanish;

const char* kSpanishStrings[] = {
    "Iron Front — Economía y Recursos (C++17 / SDL2 / WASM)", // AppTitle
    "Alimentos",                                               // ResFood
    "Madera",                                                  // ResWood
    "Hierro",                                                  // ResIron
    "Carbón",                                                  // ResCoal
    "Petróleo",                                                // ResOil
    "Dinero",                                                  // ResMoney
    "TON",                                                     // UnitTon
    "BAR",                                                     // UnitBarrel
    "$",                                                       // UnitCurrency
    "COSTA",                                                   // LabelCoast
    "INTERIOR",                                                // LabelInland
    "PAUSA",                                                   // LabelPaused
    "ACTIVO",                                                  // LabelLive
    "FECHA",                                                   // LabelDate
    "PRÓXIMOS EVENTOS",                                        // LabelNextEvents
    "(SIN EVENTOS PENDIENTES)",                                // LabelNoPending
    "ECONOMÍA",                                                // LabelEconomy
    "SIMULACIÓN",                                              // LabelSimulation
    "HISTORIAL",                                               // LabelHistory
    "DIAGNÓSTICO",                                             // LabelDiagnostics
    "RECURSOS",                                                // LabelResources
    "RESERVA",                                                 // LabelStock
    "PROD",                                                    // LabelProduction
    "CONS",                                                    // LabelConsumption
    "NETO",                                                    // LabelNet
    "INGRESOS",                                                // LabelIncome
    "GASTOS",                                                  // LabelExpenses
    "BALANCE",                                                 // LabelBalance
    "ESCASEZ",                                                 // LabelShortage
    "ESTABLE",                                                 // LabelNoShortage
    "PROV",                                                    // LabelProvinces
    "SEMILLA",                                                 // LabelSeed
    "CLIC EN PROVINCIA | [ ] SEMILLA | G AZAR | P/N FRONTERAS | C ECON | T SIM", // LabelClickHint
    "Mapa mundial inválido para inicializar el sistema económico",               // ErrEconomyInvalidWorld
    "Evento económico duplicado bloqueado",                                      // ErrEconomyDuplicateEvent
    "Desbordamiento numérico prevenido en reserva",                              // ErrEconomyOverflow
    "Advertencia de escasez de recursos detectada",                              // WarnShortageDetected
    "CICLO ECON"                                                                 // EventEconomyCycle
};

static_assert(
    sizeof(kSpanishStrings) / sizeof(kSpanishStrings[0]) == static_cast<std::size_t>(StringId::Count),
    "La tabla de cadenas en español debe coincidir con StringId::Count");

} // namespace

Locale active_locale() noexcept {
    return g_active_locale;
}

void set_locale(Locale locale) noexcept {
    // En esta fase solo está implementado el español.
    (void)locale;
    g_active_locale = Locale::Spanish;
}

const char* tr(StringId id) noexcept {
    const auto idx = static_cast<std::size_t>(id);
    if (idx >= static_cast<std::size_t>(StringId::Count)) {
        return "?";
    }
    return kSpanishStrings[idx];
}

} // namespace engine::localization
