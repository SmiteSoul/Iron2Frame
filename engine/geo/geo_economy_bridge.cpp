#include "engine/geo/geo_economy_bridge.hpp"

#include <algorithm>
#include <unordered_map>

namespace engine::geo {

namespace {

const GeoRegion* find_region_by_id(const RealScenarioPeriod& period, std::uint32_t id) noexcept {
    if (id == kInvalidGeoId) return nullptr;
    if (id < period.regions.size() && period.regions[id].id == id) {
        return &period.regions[id];
    }
    for (const GeoRegion& r : period.regions) {
        if (r.id == id) return &r;
    }
    return nullptr;
}

} // namespace

core::Error initialize_real_world_economy(
    const RealScenarioPeriod& period,
    const RealMapContext& ctx,
    const world::WorldMap& world,
    const RealToGameEconomyScale& scale,
    simulation::SimulationManager& sim,
    economy::EconomySystem& out_econ) noexcept {
    if (world.provinces.empty() || world.nations.empty()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Mapa real inválido para inicializar economía");
    }

    const std::int64_t pop_div = std::max<std::int64_t>(10000LL, scale.pop_per_food_consumption);
    const std::int64_t gdp_div = std::max<std::int64_t>(100LL, scale.gdp_mio_per_tax_unit);
    const std::int64_t ind_div = std::max<std::int64_t>(100LL, scale.gva_mio_per_iron_coal);
    const std::int64_t forest_div = std::max<std::int64_t>(50LL, scale.forest_km2_per_wood_unit);
    const std::int64_t crop_div = std::max<std::int64_t>(50LL, scale.crop_km2_per_food_unit);
    const std::int32_t global_pct = std::clamp<std::int32_t>(scale.global_output_scale_pct, 25, 400);

    // Contabilizar recursos naturales reales por región fuente
    struct RegionResourceFlags {
        bool has_coal = false;
        bool has_oil_gas = false;
        bool has_iron_copper = false;
        bool has_active_mine = false;
        double forest_km2 = 0.0;
        double crop_km2 = 0.0;
    };
    std::unordered_map<std::uint32_t, RegionResourceFlags> res_by_region;
    for (const GeoResourceFeature& rf : period.resources) {
        auto apply_to = [&](std::uint32_t rid) {
            if (rid == kInvalidGeoId) return;
            RegionResourceFlags& fl = res_by_region[rid];
            if (rf.category == NaturalResourceCategory::Coal) fl.has_coal = true;
            if (rf.category == NaturalResourceCategory::Oil || rf.category == NaturalResourceCategory::NaturalGas) {
                fl.has_oil_gas = true;
            }
            if (rf.category == NaturalResourceCategory::Iron || rf.category == NaturalResourceCategory::Copper) {
                fl.has_iron_copper = true;
            }
            if (rf.nature == ResourceDataNature::ActiveMine) fl.has_active_mine = true;
            if (rf.category == NaturalResourceCategory::Forestry && rf.has_numeric_value) {
                fl.forest_km2 = std::max(fl.forest_km2, rf.numeric_value);
            }
            if (rf.category == NaturalResourceCategory::Agriculture && rf.has_numeric_value) {
                fl.crop_km2 = std::max(fl.crop_km2, rf.numeric_value);
            }
        };
        apply_to(rf.region_id_l1);
        apply_to(rf.region_id_l2);
    }

    // Contar cuántas sub-provincias de WorldMap apuntan a la misma región fuente (para aproximación)
    std::unordered_map<std::uint32_t, std::int64_t> split_counts;
    for (const RealProvinceBinding& b : ctx.province_bindings) {
        ++split_counts[b.source_region_id];
    }

    std::vector<economy::ProvinceEconomy> overrides(world.provinces.size());
    std::int64_t total_pop = 0;

    for (std::size_t i = 0; i < world.provinces.size(); ++i) {
        const world::Province& wp = world.provinces[i];
        economy::ProvinceEconomy& pe = overrides[i];
        pe.province_id = wp.id;
        pe.nation_id = wp.nation_id;

        const RealProvinceBinding* bind = ctx.find_binding(wp.id);
        const GeoRegion* reg = (bind != nullptr) ? find_region_by_id(period, bind->source_region_id) : nullptr;
        const std::int64_t splits = (bind != nullptr && split_counts[bind->source_region_id] > 0)
            ? split_counts[bind->source_region_id]
            : 1LL;

        if (reg == nullptr) {
            pe.primary_resource = economy::ResourceId::Food;
            pe.base_production = 12;
            pe.modifier_pct = global_pct;
            pe.effective_production = (12 * static_cast<std::int64_t>(global_pct)) / 100LL;
            pe.tax_income = 14;
            continue;
        }

        const StatField& st_pop = reg->stat(RegionalStatIndex::Population);
        const StatField& st_gdp = reg->stat(RegionalStatIndex::GdpMioEur);
        const StatField& st_ind = reg->stat(RegionalStatIndex::IndustryGvaMioEur);
        const StatField& st_agri = reg->stat(RegionalStatIndex::AgriGvaMioEur);
        const StatField& st_wood = reg->stat(RegionalStatIndex::ForestKm2);
        const StatField& st_crop = reg->stat(RegionalStatIndex::CroplandKm2);

        if (st_pop.known && splits == 1LL) {
            total_pop += static_cast<std::int64_t>(st_pop.value);
        } else if (st_pop.known) {
            total_pop += static_cast<std::int64_t>(st_pop.value) / splits;
        }

        const RegionResourceFlags rflags = res_by_region[reg->id];
        const double ind_v = st_ind.known ? st_ind.value : 0.0;
        const double agri_v = st_agri.known ? st_agri.value : 0.0;
        const double wood_km2 = st_wood.known ? st_wood.value : rflags.forest_km2;
        const double crop_km2 = st_crop.known ? st_crop.value : rflags.crop_km2;

        // Elegir recurso económico primario guiado por datos reales
        std::int64_t base_prod = 10;
        if (rflags.has_oil_gas && rflags.has_active_mine) {
            pe.primary_resource = economy::ResourceId::Oil;
            base_prod = 9;
        } else if (rflags.has_coal && rflags.has_active_mine) {
            pe.primary_resource = economy::ResourceId::Coal;
            base_prod = std::max<std::int64_t>(10, static_cast<std::int64_t>(ind_v) / ind_div);
        } else if (wood_km2 / static_cast<double>(forest_div) > crop_km2 / static_cast<double>(crop_div) &&
                   wood_km2 >= 1000.0) {
            pe.primary_resource = economy::ResourceId::Wood;
            base_prod = std::max<std::int64_t>(8, static_cast<std::int64_t>(wood_km2) / forest_div);
        } else if (ind_v > 12000.0 && (ind_v > agri_v * 15.0)) {
            pe.primary_resource = (rflags.has_iron_copper || (wp.id % 2U == 0U))
                ? economy::ResourceId::Iron
                : economy::ResourceId::Coal;
            base_prod = std::max<std::int64_t>(8, static_cast<std::int64_t>(ind_v) / ind_div);
        } else if (st_gdp.known && st_gdp.value >= 120000.0 && st_pop.known && st_pop.value >= 1000000.0 &&
                   wp.area_pixels < 40U) {
            // Ciudades-Estado / polos financieros (Berlín, Hamburgo, Fráncfort)
            pe.primary_resource = economy::ResourceId::Money;
            base_prod = std::max<std::int64_t>(10, static_cast<std::int64_t>(st_gdp.value) / gdp_div);
        } else {
            pe.primary_resource = economy::ResourceId::Food;
            if (crop_km2 >= 100.0) {
                base_prod = std::max<std::int64_t>(10, static_cast<std::int64_t>(crop_km2) / crop_div);
            } else if (st_agri.known) {
                base_prod = std::max<std::int64_t>(8, static_cast<std::int64_t>(agri_v / 35.0));
            } else {
                base_prod = 14;
            }
        }

        pe.base_production = std::max<std::int64_t>(1, base_prod / splits);
        std::int32_t mod_pct = global_pct;
        if (rflags.has_active_mine) {
            mod_pct += std::clamp<std::int32_t>(scale.active_deposit_bonus_pct, 0, 200);
        }
        if (wp.is_coastal) {
            mod_pct += 10;
        }
        pe.modifier_pct = std::max<std::int32_t>(10, mod_pct);
        pe.effective_production = std::max<std::int64_t>(
            1, (pe.base_production * static_cast<std::int64_t>(pe.modifier_pct)) / 100LL);

        std::int64_t tax = 12;
        if (st_gdp.known) {
            tax = std::max<std::int64_t>(8, static_cast<std::int64_t>(st_gdp.value) / gdp_div);
        } else if (st_pop.known) {
            tax = std::max<std::int64_t>(8, static_cast<std::int64_t>(st_pop.value) / 250000LL);
        }
        pe.tax_income = std::max<std::int64_t>(4, (tax * static_cast<std::int64_t>(global_pct)) / (100LL * splits));
    }

    economy::EconomyConfig cfg = {};
    // Ajustar consumo por provincia según población total real escalada (con mínimo seguro >= 1)
    if (total_pop > 0 && !world.provinces.empty()) {
        const std::int64_t avg_food_cons = std::max<std::int64_t>(
            2, (total_pop / pop_div) / static_cast<std::int64_t>(world.provinces.size()));
        cfg.base_consumption_per_province[static_cast<std::size_t>(economy::ResourceId::Food)] =
            std::clamp<std::int64_t>(avg_food_cons, 2, 24);
    }

    return out_econ.initialize_with_provinces(world, sim, cfg, overrides);
}

} // namespace engine::geo
