#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "engine/economy/economy_system.hpp"
#include "engine/geo/geo_binary.hpp"
#include "engine/geo/geo_economy_bridge.hpp"
#include "engine/geo/geo_projector.hpp"
#include "engine/geo/geo_types.hpp"
#include "engine/simulation/simulation_manager.hpp"
#include "tests/test_harness.hpp"

namespace engine::tests {

namespace {

std::size_t count_regions_at_level(
    const geo::RealScenarioPeriod& period,
    geo::AdminDetailLevel lvl) noexcept {
    std::size_t count = 0;
    for (const geo::GeoRegion& r : period.regions) {
        if (r.detail_level == lvl) {
            ++count;
        }
    }
    return count;
}

const geo::GeoRegion* find_region_by_name(
    const geo::RealScenarioPeriod& period,
    const char* name,
    geo::AdminDetailLevel lvl) noexcept {
    for (const geo::GeoRegion& r : period.regions) {
        if (r.detail_level == lvl && r.name == name) {
            return &r;
        }
    }
    return nullptr;
}

bool contains_u32(const std::vector<std::uint32_t>& vec, std::uint32_t v) noexcept {
    for (std::uint32_t x : vec) {
        if (x == v) return true;
    }
    return false;
}

bool read_raw_file(const char* path, std::vector<std::uint8_t>& out) noexcept {
    std::FILE* f = std::fopen(path, "rb");
    if (f == nullptr) return false;
    if (std::fseek(f, 0, SEEK_END) != 0) {
        std::fclose(f);
        return false;
    }
    const long sz = std::ftell(f);
    if (sz <= 0) {
        std::fclose(f);
        return false;
    }
    std::rewind(f);
    out.resize(static_cast<std::size_t>(sz));
    const std::size_t rd = std::fread(out.data(), 1U, out.size(), f);
    std::fclose(f);
    return rd == out.size();
}

} // namespace

void test_geo_system_and_integrity(TestContext& ctx) {
    // 1. Validación de errores y corrupción binaria / CRC32
    {
        const std::uint8_t bad_magic[36] = {'B', 'A', 'D', 'M', 'A', 'G', 'I', 'C'};
        geo::RealCountryPack tmp;
        CHECK(ctx, !geo::load_geopack_from_memory(bad_magic, sizeof(bad_magic), tmp).is_ok());

        const std::uint8_t tiny[8] = {'I', 'F', 'G', 'E', 'O', '0', '0', '1'};
        CHECK(ctx, !geo::load_geopack_from_memory(tiny, sizeof(tiny), tmp).is_ok());
    }

    // Buscar archivo germany.ifgeo relativo al CWD o padre
    const char* pack_path = "data/germany.ifgeo";
    std::vector<std::uint8_t> raw_bytes;
    if (!read_raw_file(pack_path, raw_bytes)) {
        pack_path = "../data/germany.ifgeo";
        CHECK(ctx, read_raw_file(pack_path, raw_bytes));
    }
    if (raw_bytes.empty()) {
        return;
    }

    // Flip de 1 bit en el payload debe fallar CRC32
    {
        std::vector<std::uint8_t> corrupted = raw_bytes;
        corrupted[corrupted.size() - 5U] ^= 0x01U;
        geo::RealCountryPack tmp;
        CHECK(ctx, !geo::load_geopack_from_memory(corrupted.data(), corrupted.size(), tmp).is_ok());
    }

    // 2. Carga sin conexión desde disco
    geo::RealCountryPack pack;
    const core::Error load_err = geo::load_geopack_from_file(pack_path, pack);
    CHECK(ctx, load_err.is_ok());
    CHECK_EQ(ctx, pack.version, 1U);
    CHECK_STREQ(ctx, pack.country.iso3.c_str(), "DEU");
    CHECK_STREQ(ctx, pack.country.name_es.c_str(), "Alemania");
    CHECK(ctx, pack.country.available);
    CHECK_EQ(ctx, pack.periods.size(), static_cast<std::size_t>(4U));
    CHECK(ctx, pack.sources.size() >= 6U);

    // 3. Verificar período 2026 (Actual): País, 16 Länder, 401 Kreise, sin datos inventados
    const geo::RealScenarioPeriod* p2026 = pack.find_period(2026);
    CHECK(ctx, p2026 != nullptr);
    if (p2026 != nullptr) {
        CHECK_EQ(ctx, count_regions_at_level(*p2026, geo::AdminDetailLevel::Country), static_cast<std::size_t>(1U));
        CHECK_EQ(ctx, count_regions_at_level(*p2026, geo::AdminDetailLevel::Admin1), static_cast<std::size_t>(16U));
        CHECK_EQ(ctx, count_regions_at_level(*p2026, geo::AdminDetailLevel::Admin2), static_cast<std::size_t>(401U));
        CHECK(ctx, p2026->supports_level(geo::AdminDetailLevel::Country));
        CHECK(ctx, p2026->supports_level(geo::AdminDetailLevel::Admin1));
        CHECK(ctx, p2026->supports_level(geo::AdminDetailLevel::Admin2));
        CHECK(ctx, !p2026->context_countries.empty());
        CHECK(ctx, !p2026->rivers.empty());
        CHECK(ctx, !p2026->cities.empty());
        CHECK(ctx, !p2026->resources.empty());

        const geo::GeoRegion* de_country = find_region_by_name(
            *p2026, "Alemania (República Federal)", geo::AdminDetailLevel::Country);
        CHECK(ctx, de_country != nullptr);
        if (de_country != nullptr) {
            const auto& pop = de_country->stat(geo::RegionalStatIndex::Population);
            const auto& area = de_country->stat(geo::RegionalStatIndex::AreaKm2);
            CHECK(ctx, pop.known);
            CHECK(ctx, pop.value > 80000000.0 && pop.value < 86000000.0);
            CHECK(ctx, area.known);
            CHECK(ctx, area.value > 350000.0 && area.value < 362000.0);
        }

        const geo::GeoRegion* bayern = find_region_by_name(*p2026, "Bayern", geo::AdminDetailLevel::Admin1);
        const geo::GeoRegion* berlin = find_region_by_name(*p2026, "Berlin", geo::AdminDetailLevel::Admin1);
        CHECK(ctx, bayern != nullptr);
        CHECK(ctx, berlin != nullptr);
        if (bayern != nullptr) {
            CHECK(ctx, bayern->stat(geo::RegionalStatIndex::Population).known);
            CHECK(ctx, bayern->stat(geo::RegionalStatIndex::GdpMioEur).known);
            CHECK(ctx, bayern->stat(geo::RegionalStatIndex::ForestKm2).known);
            CHECK(ctx, !bayern->original_geom.polygons.empty());
            CHECK(ctx, !bayern->simplified_geom.polygons.empty());
        }

        // Simetría de vecindad entre Länder
        for (const geo::GeoRegion& r : p2026->regions) {
            if (r.detail_level != geo::AdminDetailLevel::Admin1) continue;
            for (std::uint32_t nb_id : r.neighbors) {
                CHECK(ctx, nb_id < p2026->regions.size());
                if (nb_id < p2026->regions.size()) {
                    CHECK(ctx, contains_u32(p2026->regions[nb_id].neighbors, r.id));
                }
            }
        }

        // En Kreise (NUTS-3), la cobertura forestal/cultivo LUCAS NUTS-1/2 debe figurar como Desconocido (known == false)
        bool checked_kreis = false;
        for (const geo::GeoRegion& r : p2026->regions) {
            if (r.detail_level == geo::AdminDetailLevel::Admin2) {
                CHECK(ctx, r.stat(geo::RegionalStatIndex::Population).known);
                CHECK(ctx, r.stat(geo::RegionalStatIndex::GdpMioEur).known);
                CHECK(ctx, !r.stat(geo::RegionalStatIndex::ForestKm2).known);
                CHECK(ctx, !r.stat(geo::RegionalStatIndex::CroplandKm2).known);
                checked_kreis = true;
                break;
            }
        }
        CHECK(ctx, checked_kreis);

        // Verificar que Berlín figure como capital nacional
        bool found_berlin_cap = false;
        for (const geo::GeoCity& c : p2026->cities) {
            if (c.is_national_capital && c.name.find("Berl") != std::string::npos) {
                found_berlin_cap = true;
                break;
            }
        }
        CHECK(ctx, found_berlin_cap);

        // Verificar distinción entre explotación activa y yacimiento histórico/inactivo
        bool has_active = false;
        bool has_historical = false;
        for (const geo::GeoResourceFeature& rf : p2026->resources) {
            if (rf.nature == geo::ResourceDataNature::ActiveMine ||
                rf.nature == geo::ResourceDataNature::AnnualProduction) {
                has_active = true;
            }
            if (rf.nature == geo::ResourceDataNature::InactiveHistorical) {
                has_historical = true;
            }
        }
        CHECK(ctx, has_active);
        CHECK(ctx, has_historical);
    }

    // 4. Verificar épocas históricas (1989, 1936, 1914) y ausencia de vecinos anacrónicos
    const geo::RealScenarioPeriod* p1989 = pack.find_period(1989);
    const geo::RealScenarioPeriod* p1936 = pack.find_period(1936);
    const geo::RealScenarioPeriod* p1914 = pack.find_period(1914);
    CHECK(ctx, p1989 != nullptr);
    CHECK(ctx, p1936 != nullptr);
    CHECK(ctx, p1914 != nullptr);
    if (p1989 != nullptr) {
        CHECK_EQ(ctx, count_regions_at_level(*p1989, geo::AdminDetailLevel::Admin1), static_cast<std::size_t>(2U));
        CHECK(ctx, p1989->context_countries.empty());
    }
    if (p1914 != nullptr) {
        CHECK_EQ(ctx, count_regions_at_level(*p1914, geo::AdminDetailLevel::Country), static_cast<std::size_t>(1U));
        CHECK(ctx, p1914->context_countries.empty());
        const geo::GeoRegion& imp = p1914->regions[0];
        CHECK(ctx, imp.stat(geo::RegionalStatIndex::Population).known);
        CHECK(ctx, imp.stat(geo::RegionalStatIndex::Population).value > 64000000.0 &&
                   imp.stat(geo::RegionalStatIndex::Population).value < 66000000.0);
        // PIB moderno en 1914 no se inventa
        CHECK(ctx, !imp.stat(geo::RegionalStatIndex::GdpMioEur).known);
        CHECK(ctx, !imp.stat(geo::RegionalStatIndex::ForestKm2).known);
    }

    // 5. Proyección y rasterización en todos los niveles + Subdivisión aproximada marcada
    if (p2026 != nullptr) {
        world::WorldMap w_country, w_l1, w_l2, w_approx;
        geo::RealMapContext c_country, c_l1, c_l2, c_approx;

        CHECK(ctx, geo::build_real_world_map(*p2026, geo::AdminDetailLevel::Country, false, 640, 304, w_country, c_country).is_ok());
        CHECK_EQ(ctx, w_country.provinces.size(), static_cast<std::size_t>(1U));
        CHECK(ctx, w_country.provinces[0].area_pixels > 1000U);

        CHECK(ctx, geo::build_real_world_map(*p2026, geo::AdminDetailLevel::Admin1, false, 640, 304, w_l1, c_l1).is_ok());
        CHECK_EQ(ctx, w_l1.provinces.size(), static_cast<std::size_t>(16U));
        for (const world::Province& pr : w_l1.provinces) {
            CHECK(ctx, pr.area_pixels > 0U);
        }

        CHECK(ctx, geo::build_real_world_map(*p2026, geo::AdminDetailLevel::Admin2, false, 640, 304, w_l2, c_l2).is_ok());
        CHECK_EQ(ctx, w_l2.provinces.size(), static_cast<std::size_t>(401U));
        for (const world::Province& pr : w_l2.provinces) {
            CHECK(ctx, pr.area_pixels > 0U);
        }

        CHECK(ctx, geo::build_real_world_map(*p2026, geo::AdminDetailLevel::SubdividedApprox, false, 640, 304, w_approx, c_approx).is_ok());
        CHECK(ctx, w_approx.provinces.size() > 16U);
        bool has_marked_approx = false;
        for (const geo::RealProvinceBinding& b : c_approx.province_bindings) {
            if (b.is_approximation) {
                has_marked_approx = true;
                CHECK(ctx, !b.approx_label_es.empty());
            }
        }
        CHECK(ctx, has_marked_approx);

        std::vector<std::uint32_t> rgba;
        geo::RealMapLayerOptions layers = {};
        CHECK(ctx, geo::bake_real_world_map_buffer(w_l1, c_l1, layers, world::kNoProvince, 0U, rgba).is_ok());
        CHECK_EQ(ctx, rgba.size(), static_cast<std::size_t>(640U * 304U));

        // 6. Puente económico configurable sin alterar estadísticas reales
        const double orig_bayern_pop = find_region_by_name(*p2026, "Bayern", geo::AdminDetailLevel::Admin1)
            ->stat(geo::RegionalStatIndex::Population).value;

        simulation::SimulationManager sim1;
        simulation::SimulationConfig sc = {};
        sim1.initialize(sc);
        economy::EconomySystem econ_100;
        geo::RealToGameEconomyScale scale_100 = {};
        scale_100.global_output_scale_pct = 100;
        CHECK(ctx, geo::initialize_real_world_economy(*p2026, c_l1, w_l1, scale_100, sim1, econ_100).is_ok());

        simulation::SimulationManager sim2;
        sim2.initialize(sc);
        economy::EconomySystem econ_200;
        geo::RealToGameEconomyScale scale_200 = {};
        scale_200.global_output_scale_pct = 200;
        CHECK(ctx, geo::initialize_real_world_economy(*p2026, c_l1, w_l1, scale_200, sim2, econ_200).is_ok());

        const auto* ne_100 = econ_100.nation_economy(0U);
        const auto* ne_200 = econ_200.nation_economy(0U);
        CHECK(ctx, ne_100 != nullptr);
        CHECK(ctx, ne_200 != nullptr);
        if (ne_100 != nullptr && ne_200 != nullptr) {
            CHECK(ctx, ne_200->income > ne_100->income);
        }
        const double post_bayern_pop = find_region_by_name(*p2026, "Bayern", geo::AdminDetailLevel::Admin1)
            ->stat(geo::RegionalStatIndex::Population).value;
        CHECK_NEAR(ctx, post_bayern_pop, orig_bayern_pop, 0.001);
    }
}

} // namespace engine::tests
