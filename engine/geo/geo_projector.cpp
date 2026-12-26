#include "engine/geo/geo_projector.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <unordered_map>

#include "engine/graphics/types.hpp"

namespace engine::geo {

namespace {

constexpr float kPi = 3.14159265358979323846f;

graphics::Color blend_shade(graphics::Color base, int delta) noexcept {
    const auto clamp_u8 = [](int v) noexcept -> std::uint8_t {
        return static_cast<std::uint8_t>(std::clamp(v, 0, 255));
    };
    return graphics::Color{
        clamp_u8(static_cast<int>(base.r) + delta),
        clamp_u8(static_cast<int>(base.g) + delta),
        clamp_u8(static_cast<int>(base.b) + delta),
        255U
    };
}

/// Paleta sobria de atlas militar de principios del siglo XX (16 Länder / estados).
graphics::Color nation_palette_color(std::size_t idx) noexcept {
    static constexpr graphics::Color kPalette[16] = {
        {138, 152, 122, 255}, // 01 Schleswig-Holstein
        {182, 158, 114, 255}, // 02 Hamburg
        {150, 146, 116, 255}, // 03 Niedersachsen
        {178, 138, 114, 255}, // 04 Bremen
        {162, 136, 112, 255}, // 05 Nordrhein-Westfalen
        {140, 150, 136, 255}, // 06 Hessen
        {158, 148, 126, 255}, // 07 Rheinland-Pfalz
        {132, 146, 126, 255}, // 08 Baden-Württemberg
        {148, 158, 134, 255}, // 09 Bayern
        {170, 144, 122, 255}, // 10 Saarland
        {194, 166, 112, 255}, // 11 Berlin
        {156, 142, 116, 255}, // 12 Brandenburg
        {134, 150, 138, 255}, // 13 Mecklenburg-Vorpommern
        {166, 152, 124, 255}, // 14 Sachsen
        {146, 140, 126, 255}, // 15 Sachsen-Anhalt
        {142, 154, 128, 255}, // 16 Thüringen
    };
    return kPalette[idx % 16U];
}

void draw_line_on_mask(
    int x0, int y0, int x1, int y1,
    int width, int height,
    std::vector<std::uint8_t>& mask) noexcept {
    int dx = std::abs(x1 - x0);
    int sx = (x0 < x1) ? 1 : -1;
    int dy = -std::abs(y1 - y0);
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;
    while (true) {
        if (x0 >= 0 && x0 < width && y0 >= 0 && y0 < height) {
            mask[static_cast<std::size_t>(y0) * static_cast<std::size_t>(width) +
                 static_cast<std::size_t>(x0)] = 1U;
        }
        if (x0 == x1 && y0 == y1) {
            break;
        }
        const int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

/// Rasteriza un PolySet en una máscara/grilla usando relleno par-impar por línea de barrido
/// (respeta anillos exteriores y huecos interiores).
template <typename Setter>
void rasterize_polyset(
    const PolySet& polyset,
    const GeoProjection& proj,
    int width,
    int height,
    Setter&& set_pixel) noexcept {
    std::vector<float> intersections;
    for (const GeoPolygon& poly : polyset.polygons) {
        if (poly.rings.empty()) {
            continue;
        }
        // Precalcular anillos proyectados y caja delimitadora Y
        struct ProjRing {
            std::vector<std::pair<float, float>> pts;
        };
        std::vector<ProjRing> rings(poly.rings.size());
        float min_y = static_cast<float>(height);
        float max_y = -1.0f;
        for (std::size_t ri = 0; ri < poly.rings.size(); ++ri) {
            const auto& src = poly.rings[ri].points;
            rings[ri].pts.resize(src.size());
            for (std::size_t pi = 0; pi < src.size(); ++pi) {
                float px = 0.0f, py = 0.0f;
                proj.lonlat_to_map(src[pi].lon_deg(), src[pi].lat_deg(), px, py);
                rings[ri].pts[pi] = {px, py};
                if (ri == 0) {
                    min_y = std::min(min_y, py);
                    max_y = std::max(max_y, py);
                }
            }
        }

        const int y_start = std::max(0, static_cast<int>(std::floor(min_y)));
        const int y_end = std::min(height - 1, static_cast<int>(std::ceil(max_y)));

        for (int y = y_start; y <= y_end; ++y) {
            const float sy = static_cast<float>(y) + 0.5f;
            intersections.clear();
            for (const ProjRing& r : rings) {
                const std::size_t n = r.pts.size();
                if (n < 3U) continue;
                for (std::size_t i = 0, j = n - 1U; i < n; j = i++) {
                    const float x0 = r.pts[j].first;
                    const float y0 = r.pts[j].second;
                    const float x1 = r.pts[i].first;
                    const float y1 = r.pts[i].second;
                    if ((y0 <= sy && y1 > sy) || (y1 <= sy && y0 > sy)) {
                        const float t = (sy - y0) / (y1 - y0);
                        intersections.push_back(x0 + t * (x1 - x0));
                    }
                }
            }
            std::sort(intersections.begin(), intersections.end());
            for (std::size_t k = 0; k + 1U < intersections.size(); k += 2U) {
                const int x_start = std::max(0, static_cast<int>(std::ceil(intersections[k] - 0.5f)));
                const int x_end = std::min(width - 1, static_cast<int>(std::floor(intersections[k + 1U] - 0.5f)));
                for (int x = x_start; x <= x_end; ++x) {
                    set_pixel(x, y);
                }
            }
        }
    }
}

void draw_polyset_outline_mask(
    const PolySet& polyset,
    const GeoProjection& proj,
    int width,
    int height,
    std::vector<std::uint8_t>& mask) noexcept {
    for (const GeoPolygon& poly : polyset.polygons) {
        for (const GeoRing& ring : poly.rings) {
            if (ring.points.size() < 2U) continue;
            for (std::size_t i = 1; i < ring.points.size(); ++i) {
                float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
                proj.lonlat_to_map(ring.points[i - 1U].lon_deg(), ring.points[i - 1U].lat_deg(), x0, y0);
                proj.lonlat_to_map(ring.points[i].lon_deg(), ring.points[i].lat_deg(), x1, y1);
                draw_line_on_mask(
                    static_cast<int>(std::lround(x0)),
                    static_cast<int>(std::lround(y0)),
                    static_cast<int>(std::lround(x1)),
                    static_cast<int>(std::lround(y1)),
                    width,
                    height,
                    mask);
            }
        }
    }
}

bool point_in_ring(float lon, float lat, const GeoRing& ring) noexcept {
    bool inside = false;
    const std::size_t n = ring.points.size();
    if (n < 3U) return false;
    for (std::size_t i = 0, j = n - 1U; i < n; j = i++) {
        const float xi = ring.points[i].lon_deg();
        const float yi = ring.points[i].lat_deg();
        const float xj = ring.points[j].lon_deg();
        const float yj = ring.points[j].lat_deg();
        if (((yi > lat) != (yj > lat)) &&
            (lon < (xj - xi) * (lat - yi) / ((std::fabs(yj - yi) > 1e-6f) ? (yj - yi) : 1e-6f) + xi)) {
            inside = !inside;
        }
    }
    return inside;
}

} // namespace

void GeoProjection::fit_bounds(
    float bbox_min_lon,
    float bbox_min_lat,
    float bbox_max_lon,
    float bbox_max_lat,
    int map_width,
    int map_height,
    float margin_ratio) noexcept {
    min_lon = bbox_min_lon;
    min_lat = bbox_min_lat;
    max_lon = bbox_max_lon;
    max_lat = bbox_max_lat;
    width = std::max(1, map_width);
    height = std::max(1, map_height);

    const float mid_lat_rad = 0.5f * (min_lat + max_lat) * (kPi / 180.0f);
    cos_mid_lat = std::max(0.2f, std::cos(mid_lat_rad));

    const float span_x = std::max(0.1f, (max_lon - min_lon) * cos_mid_lat);
    const float span_y = std::max(0.1f, max_lat - min_lat);

    const float avail_w = static_cast<float>(width) * (1.0f - 2.0f * margin_ratio);
    const float avail_h = static_cast<float>(height) * (1.0f - 2.0f * margin_ratio);
    pixels_per_deg = std::min(avail_w / span_x, avail_h / span_y);

    const float mid_lon = 0.5f * (min_lon + max_lon);
    const float mid_lat = 0.5f * (min_lat + max_lat);
    offset_x = static_cast<float>(width) * 0.5f - mid_lon * cos_mid_lat * pixels_per_deg;
    offset_y = static_cast<float>(height) * 0.5f + mid_lat * pixels_per_deg;
}

void GeoProjection::lonlat_to_map(float lon, float lat, float& out_x, float& out_y) const noexcept {
    out_x = lon * cos_mid_lat * pixels_per_deg + offset_x;
    out_y = offset_y - lat * pixels_per_deg;
}

void GeoProjection::map_to_lonlat(float mx, float my, float& out_lon, float& out_lat) const noexcept {
    const float safe_ppd = (pixels_per_deg > 1e-4f) ? pixels_per_deg : 1.0f;
    out_lon = (mx - offset_x) / (cos_mid_lat * safe_ppd);
    out_lat = (offset_y - my) / safe_ppd;
}

bool point_in_polyset(float lon, float lat, const PolySet& polys) noexcept {
    for (const GeoPolygon& poly : polys.polygons) {
        if (poly.rings.empty()) continue;
        if (!point_in_ring(lon, lat, poly.rings[0])) {
            continue;
        }
        bool in_hole = false;
        for (std::size_t ri = 1U; ri < poly.rings.size(); ++ri) {
            if (point_in_ring(lon, lat, poly.rings[ri])) {
                in_hole = true;
                break;
            }
        }
        if (!in_hole) {
            return true;
        }
    }
    return false;
}

core::Error build_real_world_map(
    const RealScenarioPeriod& period,
    AdminDetailLevel requested_level,
    bool use_original_geometry,
    int map_width,
    int map_height,
    world::WorldMap& out_world,
    RealMapContext& out_ctx) noexcept {
    if (map_width <= 0 || map_height <= 0 || period.regions.empty()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Escenario geográfico o dimensiones inválidas");
    }

    AdminDetailLevel effective_level = requested_level;
    if (!period.supports_level(effective_level)) {
        effective_level = period.default_level;
    }

    const AdminDetailLevel source_level =
        (effective_level == AdminDetailLevel::SubdividedApprox) ? AdminDetailLevel::Admin1 : effective_level;

    std::vector<const GeoRegion*> active_regions;
    std::vector<const GeoRegion*> nation_groups;
    for (const GeoRegion& r : period.regions) {
        if (r.detail_level == source_level) {
            active_regions.push_back(&r);
        }
        if (r.detail_level == AdminDetailLevel::Admin1) {
            nation_groups.push_back(&r);
        }
    }
    if (nation_groups.empty()) {
        for (const GeoRegion& r : period.regions) {
            if (r.detail_level == AdminDetailLevel::Country) {
                nation_groups.push_back(&r);
            }
        }
    }
    if (active_regions.empty()) {
        for (const GeoRegion& r : period.regions) {
            active_regions.push_back(&r);
        }
    }

    out_world = world::WorldMap{};
    out_world.width = map_width;
    out_world.height = map_height;
    out_world.params.width = map_width;
    out_world.params.height = map_height;
    out_world.params.seed = static_cast<std::uint64_t>(period.year);
    const std::size_t px_count = static_cast<std::size_t>(map_width) * static_cast<std::size_t>(map_height);
    out_world.elevation.assign(px_count, 0.25f);
    out_world.land_mask.assign(px_count, 0U);
    out_world.landmass_id.assign(px_count, 0U);
    out_world.water_distance.assign(px_count, 255U);
    out_world.province_map.assign(px_count, world::kNoProvince);

    out_ctx = RealMapContext{};
    out_ctx.year = period.year;
    out_ctx.detail_level = effective_level;
    out_ctx.projection.fit_bounds(period.min_lon, period.min_lat, period.max_lon, period.max_lat,
                                  map_width, map_height, 0.055f);
    out_ctx.neighbor_land_mask.assign(px_count, 0U);
    out_ctx.neighbor_border_mask.assign(px_count, 0U);

    // 1. Países vecinos de contexto (si existen en esta época)
    for (const ContextPolygon& cp : period.context_countries) {
        rasterize_polyset(
            cp.simplified_geom, out_ctx.projection, map_width, map_height,
            [&](int x, int y) {
                out_ctx.neighbor_land_mask[static_cast<std::size_t>(y) * static_cast<std::size_t>(map_width) +
                                           static_cast<std::size_t>(x)] = 1U;
            });
        draw_polyset_outline_mask(
            cp.simplified_geom, out_ctx.projection, map_width, map_height,
            out_ctx.neighbor_border_mask);
    }

    // 2. Naciones / Estados superiores para agrupación cromática y económica
    std::unordered_map<std::uint32_t, std::uint8_t> region_id_to_nation_idx;
    out_world.nations.reserve(nation_groups.size());
    for (std::size_t ni = 0; ni < nation_groups.size() && ni < 254U; ++ni) {
        const GeoRegion* nr = nation_groups[ni];
        world::Nation wn;
        wn.id = static_cast<std::uint8_t>(ni);
        wn.name = nr->name;
        wn.color = nation_palette_color(ni);
        wn.accent_color = blend_shade(wn.color, 26);
        out_ctx.projection.lonlat_to_map(nr->centroid_lon, nr->centroid_lat, wn.center_x, wn.center_y);
        region_id_to_nation_idx[nr->id] = wn.id;
        out_world.nations.push_back(std::move(wn));
    }
    if (out_world.nations.empty()) {
        world::Nation wn;
        wn.id = 0;
        wn.name = period.title_es;
        wn.color = nation_palette_color(0);
        out_world.nations.push_back(std::move(wn));
    }

    auto resolve_nation_id = [&](const GeoRegion* r) -> std::uint8_t {
        auto it = region_id_to_nation_idx.find(r->id);
        if (it != region_id_to_nation_idx.end()) return it->second;
        auto itp = region_id_to_nation_idx.find(r->parent_id);
        if (itp != region_id_to_nation_idx.end()) return itp->second;
        return 0U;
    };

    // 3. Rasterizar regiones activas (con subdivisión aproximada opcional sobre Admin1)
    if (effective_level != AdminDetailLevel::SubdividedApprox) {
        out_world.provinces.reserve(active_regions.size());
        out_ctx.province_bindings.reserve(active_regions.size());
        for (std::size_t i = 0; i < active_regions.size(); ++i) {
            const GeoRegion* reg = active_regions[i];
            const auto pid = static_cast<std::uint16_t>(i);
            const std::uint8_t nid = resolve_nation_id(reg);

            world::Province wp;
            wp.id = pid;
            wp.name = reg->name;
            wp.nation_id = nid;
            wp.landmass_id = 1U;
            wp.is_coastal = reg->is_coastal;
            wp.shade_variant = static_cast<std::int8_t>((static_cast<int>(i) % 3) - 1);
            wp.min_x = map_width;
            wp.min_y = map_height;
            wp.max_x = -1;
            wp.max_y = -1;

            const PolySet& geom = (use_original_geometry && !reg->original_geom.polygons.empty())
                ? reg->original_geom
                : reg->simplified_geom;

            double sum_x = 0.0, sum_y = 0.0;
            rasterize_polyset(
                geom, out_ctx.projection, map_width, map_height,
                [&](int x, int y) {
                    const std::size_t idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(map_width) +
                                            static_cast<std::size_t>(x);
                    out_world.land_mask[idx] = 1U;
                    out_world.landmass_id[idx] = 1U;
                    out_world.province_map[idx] = pid;
                    out_world.elevation[idx] = 0.56f;
                    ++wp.area_pixels;
                    sum_x += static_cast<double>(x);
                    sum_y += static_cast<double>(y);
                    wp.min_x = std::min(wp.min_x, x);
                    wp.min_y = std::min(wp.min_y, y);
                    wp.max_x = std::max(wp.max_x, x);
                    wp.max_y = std::max(wp.max_y, y);
                });

            // Garantizar al menos 1 píxel visible para microciudades-estado (ej. Schweinfurt/Memmingen)
            if (wp.area_pixels == 0U) {
                float cx = 0.0f, cy = 0.0f;
                out_ctx.projection.lonlat_to_map(reg->centroid_lon, reg->centroid_lat, cx, cy);
                const int px = std::clamp(static_cast<int>(std::lround(cx)), 0, map_width - 1);
                const int py = std::clamp(static_cast<int>(std::lround(cy)), 0, map_height - 1);
                const std::size_t idx = static_cast<std::size_t>(py) * static_cast<std::size_t>(map_width) +
                                        static_cast<std::size_t>(px);
                out_world.land_mask[idx] = 1U;
                out_world.landmass_id[idx] = 1U;
                out_world.province_map[idx] = pid;
                wp.area_pixels = 1U;
                wp.min_x = wp.max_x = px;
                wp.min_y = wp.max_y = py;
                wp.center_x = static_cast<float>(px);
                wp.center_y = static_cast<float>(py);
            } else {
                wp.center_x = static_cast<float>(sum_x / static_cast<double>(wp.area_pixels));
                wp.center_y = static_cast<float>(sum_y / static_cast<double>(wp.area_pixels));
            }

            if (nid < out_world.nations.size()) {
                out_world.nations[nid].provinces.push_back(pid);
                out_world.nations[nid].total_area += wp.area_pixels;
            }
            out_world.provinces.push_back(std::move(wp));
            out_ctx.province_bindings.push_back(RealProvinceBinding{
                pid, reg->id, reg->is_approximation, reg->approx_method_es
            });
        }
    } else {
        // Subdivisión adicional derivada: divide cada Land amplio en sectores internos regulares
        // dentro de sus límites reales y marca explícitamente cada celda como aproximación.
        std::vector<std::uint32_t> parent_mask(px_count, kInvalidGeoId);
        std::unordered_map<std::uint32_t, const GeoRegion*> by_id;
        for (const GeoRegion* reg : active_regions) {
            by_id[reg->id] = reg;
            const PolySet& geom = (use_original_geometry && !reg->original_geom.polygons.empty())
                ? reg->original_geom
                : reg->simplified_geom;
            rasterize_polyset(
                geom, out_ctx.projection, map_width, map_height,
                [&](int x, int y) {
                    const std::size_t idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(map_width) +
                                            static_cast<std::size_t>(x);
                    parent_mask[idx] = reg->id;
                    out_world.land_mask[idx] = 1U;
                    out_world.landmass_id[idx] = 1U;
                    out_world.elevation[idx] = 0.56f;
                });
        }

        // Agrupar píxeles por Land y subdividir los más grandes en subsectores ~3x3 (o ~2x2)
        struct BBoxI { int minx = 9999, miny = 9999, maxx = -1, maxy = -1; int count = 0; };
        std::unordered_map<std::uint32_t, BBoxI> land_boxes;
        for (int y = 0; y < map_height; ++y) {
            for (int x = 0; x < map_width; ++x) {
                const std::uint32_t rid = parent_mask[static_cast<std::size_t>(y) * static_cast<std::size_t>(map_width) +
                                                      static_cast<std::size_t>(x)];
                if (rid == kInvalidGeoId) continue;
                BBoxI& b = land_boxes[rid];
                b.minx = std::min(b.minx, x);
                b.miny = std::min(b.miny, y);
                b.maxx = std::max(b.maxx, x);
                b.maxy = std::max(b.maxy, y);
                ++b.count;
            }
        }

        for (const GeoRegion* reg : active_regions) {
            const auto bit = land_boxes.find(reg->id);
            if (bit == land_boxes.end() || bit->second.count == 0) continue;
            const BBoxI& bb = bit->second;
            const int gx = (bb.count > 2400) ? 3 : ((bb.count > 550) ? 2 : 1);
            const int gy = (bb.count > 2400) ? 3 : ((bb.count > 550) ? 2 : 1);
            const int span_x = std::max(1, bb.maxx - bb.minx + 1);
            const int span_y = std::max(1, bb.maxy - bb.miny + 1);

            for (int sy = 0; sy < gy; ++sy) {
                for (int sx = 0; sx < gx; ++sx) {
                    const int x0 = bb.minx + (sx * span_x) / gx;
                    const int x1 = bb.minx + ((sx + 1) * span_x) / gx;
                    const int y0 = bb.miny + (sy * span_y) / gy;
                    const int y1 = bb.miny + ((sy + 1) * span_y) / gy;

                    std::uint32_t cell_px = 0;
                    double sumx = 0.0, sumy = 0.0;
                    int pminx = map_width, pminy = map_height, pmaxx = -1, pmaxy = -1;
                    const auto pid = static_cast<std::uint16_t>(out_world.provinces.size());
                    for (int y = y0; y < y1; ++y) {
                        for (int x = x0; x < x1; ++x) {
                            const std::size_t idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(map_width) +
                                                    static_cast<std::size_t>(x);
                            if (parent_mask[idx] != reg->id) continue;
                            out_world.province_map[idx] = pid;
                            ++cell_px;
                            sumx += static_cast<double>(x);
                            sumy += static_cast<double>(y);
                            pminx = std::min(pminx, x);
                            pminy = std::min(pminy, y);
                            pmaxx = std::max(pmaxx, x);
                            pmaxy = std::max(pmaxy, y);
                        }
                    }
                    if (cell_px == 0U) continue;
                    const std::uint8_t nid = resolve_nation_id(reg);
                    world::Province wp;
                    wp.id = pid;
                    char subname[96];
                    if (gx == 1 && gy == 1) {
                        std::snprintf(subname, sizeof(subname), "%s", reg->name.c_str());
                    } else {
                        std::snprintf(subname, sizeof(subname), "%s (Sector %d-%d aprox.)",
                                      reg->name.c_str(), sy + 1, sx + 1);
                    }
                    wp.name = subname;
                    wp.nation_id = nid;
                    wp.landmass_id = 1U;
                    wp.area_pixels = cell_px;
                    wp.center_x = static_cast<float>(sumx / static_cast<double>(cell_px));
                    wp.center_y = static_cast<float>(sumy / static_cast<double>(cell_px));
                    wp.min_x = pminx;
                    wp.min_y = pminy;
                    wp.max_x = pmaxx;
                    wp.max_y = pmaxy;
                    wp.is_coastal = reg->is_coastal;
                    wp.shade_variant = static_cast<std::int8_t>(((sx + sy) % 3) - 1);
                    if (nid < out_world.nations.size()) {
                        out_world.nations[nid].provinces.push_back(pid);
                        out_world.nations[nid].total_area += cell_px;
                    }
                    out_world.provinces.push_back(std::move(wp));
                    out_ctx.province_bindings.push_back(RealProvinceBinding{
                        pid,
                        reg->id,
                        (gx > 1 || gy > 1),
                        (gx > 1 || gy > 1)
                            ? "Subdivisión aproximada en cuadrícula dentro del contorno oficial del Land"
                            : ""
                    });
                }
            }
        }
    }

    // 4. Bandas costeras rápidas sobre agua alrededor de Alemania
    for (int y = 0; y < map_height; ++y) {
        for (int x = 0; x < map_width; ++x) {
            const std::size_t idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(map_width) +
                                    static_cast<std::size_t>(x);
            if (out_world.land_mask[idx] != 0U) {
                out_world.water_distance[idx] = 0U;
                continue;
            }
            bool near1 = false, near3 = false;
            for (int dy = -3; dy <= 3 && !near1; ++dy) {
                const int ny = y + dy;
                if (ny < 0 || ny >= map_height) continue;
                for (int dx = -3; dx <= 3; ++dx) {
                    const int nx = x + dx;
                    if (nx < 0 || nx >= map_width) continue;
                    if (out_world.land_mask[static_cast<std::size_t>(ny) * static_cast<std::size_t>(map_width) +
                                            static_cast<std::size_t>(nx)] != 0U) {
                        if (std::abs(dx) <= 1 && std::abs(dy) <= 1) {
                            near1 = true;
                        }
                        near3 = true;
                    }
                }
            }
            out_world.water_distance[idx] = near1 ? 1U : (near3 ? 3U : 12U);
        }
    }

    // 5. Recalcular vecinos de píxeles en WorldMap + puntos de cruce fronterizo
    struct EdgeAccum {
        std::uint32_t len = 0U;
        double sum_x = 0.0;
        double sum_y = 0.0;
    };
    std::unordered_map<std::uint32_t, EdgeAccum> edge_accum;
    for (int y = 0; y < map_height; ++y) {
        for (int x = 0; x < map_width; ++x) {
            const std::uint16_t a = out_world.province_at(x, y);
            if (a == world::kNoProvince) continue;
            if (x + 1 < map_width) {
                const std::uint16_t b = out_world.province_at(x + 1, y);
                if (b != world::kNoProvince && b != a) {
                    const std::uint16_t lo = std::min(a, b);
                    const std::uint16_t hi = std::max(a, b);
                    EdgeAccum& ea = edge_accum[(static_cast<std::uint32_t>(lo) << 16U) | static_cast<std::uint32_t>(hi)];
                    ++ea.len;
                    ea.sum_x += static_cast<double>(x) + 0.5;
                    ea.sum_y += static_cast<double>(y);
                }
            }
            if (y + 1 < map_height) {
                const std::uint16_t b = out_world.province_at(x, y + 1);
                if (b != world::kNoProvince && b != a) {
                    const std::uint16_t lo = std::min(a, b);
                    const std::uint16_t hi = std::max(a, b);
                    EdgeAccum& ea = edge_accum[(static_cast<std::uint32_t>(lo) << 16U) | static_cast<std::uint32_t>(hi)];
                    ++ea.len;
                    ea.sum_x += static_cast<double>(x);
                    ea.sum_y += static_cast<double>(y) + 0.5;
                }
            }
        }
    }
    for (const auto& kv : edge_accum) {
        const auto a = static_cast<std::uint16_t>(kv.first >> 16U);
        const auto b = static_cast<std::uint16_t>(kv.first & 0xFFFFU);
        if (a < out_world.provinces.size() && b < out_world.provinces.size()) {
            const float bx = static_cast<float>(kv.second.sum_x / static_cast<double>(std::max(1U, kv.second.len)));
            const float by = static_cast<float>(kv.second.sum_y / static_cast<double>(std::max(1U, kv.second.len)));
            out_world.provinces[a].neighbors.push_back(world::ProvinceNeighbor{b, kv.second.len, bx, by, true});
            out_world.provinces[b].neighbors.push_back(world::ProvinceNeighbor{a, kv.second.len, bx, by, true});
        }
    }

    // 6. Proyectar ríos, ciudades y marcadores de recursos naturales
    out_ctx.rivers.reserve(period.rivers.size());
    for (const GeoRiver& rv : period.rivers) {
        for (const auto& line : rv.lines) {
            ProjectedRiverLine pl;
            pl.name = rv.name;
            pl.importance = rv.importance;
            pl.points.reserve(line.size());
            for (const GeoCoordMicro& pt : line) {
                float sx = 0.0f, sy = 0.0f;
                out_ctx.projection.lonlat_to_map(pt.lon_deg(), pt.lat_deg(), sx, sy);
                pl.points.emplace_back(static_cast<int>(std::lround(sx)), static_cast<int>(std::lround(sy)));
            }
            if (pl.points.size() >= 2U) {
                out_ctx.rivers.push_back(std::move(pl));
            }
        }
    }

    out_ctx.cities.reserve(period.cities.size());
    for (std::uint32_t ci = 0; ci < period.cities.size(); ++ci) {
        float sx = 0.0f, sy = 0.0f;
        out_ctx.projection.lonlat_to_map(period.cities[ci].lon, period.cities[ci].lat, sx, sy);
        const int mx = static_cast<int>(std::lround(sx));
        const int my = static_cast<int>(std::lround(sy));
        if (mx >= -10 && mx < map_width + 10 && my >= -10 && my < map_height + 10) {
            out_ctx.cities.push_back(ProjectedCityMarker{ci, mx, my});
        }
    }

    out_ctx.resources.reserve(period.resources.size());
    for (std::uint32_t ri = 0; ri < period.resources.size(); ++ri) {
        float sx = 0.0f, sy = 0.0f;
        out_ctx.projection.lonlat_to_map(period.resources[ri].lon, period.resources[ri].lat, sx, sy);
        const int mx = static_cast<int>(std::lround(sx));
        const int my = static_cast<int>(std::lround(sy));
        if (mx >= 0 && mx < map_width && my >= 0 && my < map_height) {
            out_ctx.resources.push_back(ProjectedResourceMarker{ri, mx, my});
        }
    }

    // Llenar informe resumido del WorldMap
    out_world.report.valid = !out_world.provinces.empty();
    out_world.report.province_count = static_cast<int>(out_world.provinces.size());
    out_world.report.nation_count = static_cast<int>(out_world.nations.size());
    out_world.report.landmass_count = 1;
    std::uint32_t land_px = 0;
    for (std::uint8_t m : out_world.land_mask) {
        if (m != 0U) ++land_px;
    }
    out_world.report.land_ratio = static_cast<float>(land_px) / static_cast<float>(px_count);

    return core::Error::ok();
}

core::Error bake_real_world_map_buffer(
    const world::WorldMap& world,
    const RealMapContext& ctx,
    const RealMapLayerOptions& layers,
    std::uint16_t hovered_province,
    std::uint16_t selected_province,
    std::vector<std::uint32_t>& out_rgba32) noexcept {
    if (world.width <= 0 || world.height <= 0) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Mapa vacío");
    }
    const int w = world.width;
    const int h = world.height;
    const std::size_t total = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    out_rgba32.resize(total);

    using graphics::Color;
    constexpr Color kDeepSea{26, 44, 60, 255};
    constexpr Color kMidSea{32, 54, 72, 255};
    constexpr Color kShallowSea{42, 68, 88, 255};
    constexpr Color kNeighborLand{50, 56, 58, 255};
    constexpr Color kNeighborBorder{68, 76, 78, 255};
    constexpr Color kCoastInk{20, 24, 22, 255};
    constexpr Color kBorderCountry{22, 24, 22, 255};
    constexpr Color kBorderRegional{64, 68, 60, 255};
    constexpr Color kRiverBlue{58, 114, 158, 255};

    // 1. Base de océanos, contexto vecino y regiones reales
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::size_t idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(w) +
                                    static_cast<std::size_t>(x);
            const std::uint16_t pid = world.province_map[idx];
            if (pid == world::kNoProvince || pid >= world.provinces.size()) {
                if (layers.show_neighbor_context &&
                    idx < ctx.neighbor_land_mask.size() &&
                    ctx.neighbor_land_mask[idx] != 0U) {
                    const bool nb = (idx < ctx.neighbor_border_mask.size() && ctx.neighbor_border_mask[idx] != 0U);
                    out_rgba32[idx] = graphics::pack_rgba32(nb ? kNeighborBorder : kNeighborLand);
                } else {
                    const std::uint8_t wd = world.water_distance[idx];
                    const Color c = (wd <= 1U) ? kShallowSea : ((wd <= 3U) ? kMidSea : kDeepSea);
                    out_rgba32[idx] = graphics::pack_rgba32(c);
                }
                continue;
            }

            const world::Province& wp = world.provinces[pid];
            Color base = (wp.nation_id < world.nations.size())
                ? world.nations[wp.nation_id].color
                : nation_palette_color(0);
            base = blend_shade(base, static_cast<int>(wp.shade_variant) * 7);

            const bool is_sel = (pid == selected_province);
            const bool is_hov = (pid == hovered_province);
            if (is_sel) {
                base = blend_shade(base, 28);
            } else if (is_hov) {
                base = blend_shade(base, 14);
            }

            const std::uint16_t p_left  = (x > 0)     ? world.province_map[idx - 1U] : world::kNoProvince;
            const std::uint16_t p_right = (x + 1 < w) ? world.province_map[idx + 1U] : world::kNoProvince;
            const std::uint16_t p_up    = (y > 0)     ? world.province_map[idx - static_cast<std::size_t>(w)] : world::kNoProvince;
            const std::uint16_t p_down  = (y + 1 < h) ? world.province_map[idx + static_cast<std::size_t>(w)] : world::kNoProvince;

            const bool touches_ext =
                (p_left == world::kNoProvince || p_right == world::kNoProvince ||
                 p_up == world::kNoProvince || p_down == world::kNoProvince);
            const bool touches_diff_prov =
                (p_left != pid || p_right != pid || p_up != pid || p_down != pid);

            if (is_sel && touches_diff_prov) {
                out_rgba32[idx] = graphics::pack_rgba32(Color{228, 194, 102, 255});
            } else if (touches_ext && layers.show_country_borders) {
                out_rgba32[idx] = graphics::pack_rgba32(kCoastInk);
            } else if (touches_diff_prov) {
                const auto check_nat = [&](std::uint16_t op) noexcept -> bool {
                    return op != world::kNoProvince && op < world.provinces.size() &&
                           world.provinces[op].nation_id != wp.nation_id;
                };
                const bool diff_nation = check_nat(p_left) || check_nat(p_right) || check_nat(p_up) || check_nat(p_down);
                if (diff_nation && layers.show_country_borders) {
                    out_rgba32[idx] = graphics::pack_rgba32(kBorderCountry);
                } else if (layers.show_regional_borders) {
                    out_rgba32[idx] = graphics::pack_rgba32(kBorderRegional);
                } else {
                    out_rgba32[idx] = graphics::pack_rgba32(base);
                }
            } else {
                out_rgba32[idx] = graphics::pack_rgba32(base);
            }
        }
    }

    // 2. Ríos principales sobre el búfer horneado
    if (layers.show_rivers) {
        std::vector<std::uint8_t> river_mask(total, 0U);
        for (const ProjectedRiverLine& rl : ctx.rivers) {
            for (std::size_t i = 1U; i < rl.points.size(); ++i) {
                draw_line_on_mask(
                    rl.points[i - 1U].first, rl.points[i - 1U].second,
                    rl.points[i].first, rl.points[i].second,
                    w, h, river_mask);
            }
        }
        const std::uint32_t river_px = graphics::pack_rgba32(kRiverBlue);
        for (std::size_t i = 0; i < total; ++i) {
            if (river_mask[i] != 0U && world.land_mask[i] != 0U) {
                out_rgba32[i] = river_px;
            }
        }
    }

    return core::Error::ok();
}

} // namespace engine::geo
