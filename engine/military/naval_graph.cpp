#include "engine/military/naval_graph.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <queue>
#include <unordered_map>
#include <utility>

namespace engine::military {

namespace {

constexpr std::uint8_t kStraitMaxWaterDist = 4U;

inline std::uint64_t fnv1a_u64(std::uint64_t h, std::uint64_t v) noexcept {
    h ^= v;
    h *= 1099511628211ULL;
    return h;
}

inline float node_dist(const NavalNode& a, const NavalNode& b) noexcept {
    const float dx = a.x - b.x;
    const float dy = a.y - b.y;
    return std::sqrt(dx * dx + dy * dy);
}

inline int round_px(float v) noexcept {
    return static_cast<int>(std::lround(v));
}

struct CellCompKey {
    int gx;
    int gy;
    std::uint32_t comp;
    bool operator<(const CellCompKey& o) const noexcept {
        if (gy != o.gy) return gy < o.gy;
        if (gx != o.gx) return gx < o.gx;
        return comp < o.comp;
    }
};

} // namespace

void NavalGraph::clear() noexcept {
    width_ = 0;
    height_ = 0;
    cell_size_ = 16;
    water_mask_.clear();
    water_component_.clear();
    water_distance_.clear();
    nodes_.clear();
    province_ports_.clear();
    stats_ = {};
}

bool NavalGraph::is_water(int x, int y) const noexcept {
    if (x < 0 || y < 0 || x >= width_ || y >= height_) {
        return false;
    }
    const std::size_t idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) +
                            static_cast<std::size_t>(x);
    return water_mask_[idx] != 0U;
}

std::uint32_t NavalGraph::water_component_at(int x, int y) const noexcept {
    if (x < 0 || y < 0 || x >= width_ || y >= height_) {
        return 0U;
    }
    const std::size_t idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) +
                            static_cast<std::size_t>(x);
    return water_component_[idx];
}

bool NavalGraph::segment_is_pure_water(
    int x0,
    int y0,
    int x1,
    int y1,
    std::uint8_t* out_min_water_dist) const noexcept {
    if (!is_water(x0, y0) || !is_water(x1, y1)) {
        return false;
    }
    std::uint8_t min_wd = 255U;
    auto visit_ok = [&](int px, int py) noexcept -> bool {
        if (!is_water(px, py)) return false;
        const std::size_t idx = static_cast<std::size_t>(py) * static_cast<std::size_t>(width_) +
                                static_cast<std::size_t>(px);
        if (water_distance_[idx] < min_wd) {
            min_wd = water_distance_[idx];
        }
        return true;
    };

    // Supercover Bresenham: verifica también las esquinas ortogonales en pasos diagonales
    // para impedir que una arista "corte" en diagonal a través de un istmo de 1 píxel.
    int dx = std::abs(x1 - x0);
    int dy = std::abs(y1 - y0);
    const int sx = (x0 < x1) ? 1 : -1;
    const int sy = (y0 < y1) ? 1 : -1;
    int err = dx - dy;
    int x = x0;
    int y = y0;

    if (!visit_ok(x, y)) return false;
    while (x != x1 || y != y1) {
        const int e2 = err * 2;
        const int prev_x = x;
        const int prev_y = y;
        bool step_x = false;
        bool step_y = false;
        if (e2 > -dy) {
            err -= dy;
            x += sx;
            step_x = true;
        }
        if (e2 < dx) {
            err += dx;
            y += sy;
            step_y = true;
        }
        if (step_x && step_y) {
            // En paso diagonal exigimos al menos ambos adyacentes como agua para evitar fugas.
            if (!is_water(x, prev_y) || !is_water(prev_x, y)) {
                return false;
            }
        }
        if (!visit_ok(x, y)) return false;
    }

    if (out_min_water_dist != nullptr) {
        *out_min_water_dist = min_wd;
    }
    return true;
}

bool NavalGraph::has_edge(std::uint32_t a, std::uint32_t b) const noexcept {
    if (a >= nodes_.size()) return false;
    for (const NavalEdge& e : nodes_[a].edges) {
        if (e.to == b) return true;
    }
    return false;
}

void NavalGraph::add_undirected_edge(
    std::uint32_t a,
    std::uint32_t b,
    float dist,
    bool is_strait) noexcept {
    if (a == b || a >= nodes_.size() || b >= nodes_.size()) return;
    if (has_edge(a, b)) return;
    nodes_[a].edges.push_back(NavalEdge{b, dist, is_strait});
    nodes_[b].edges.push_back(NavalEdge{a, dist, is_strait});
    ++stats_.total_edges;
    if (is_strait) {
        ++stats_.strait_edges;
    }
}

void NavalGraph::build(
    const world::WorldMap& world,
    const std::vector<std::uint8_t>* extra_land_mask,
    int cell_size) {
    clear();
    if (world.width <= 0 || world.height <= 0 || world.land_mask.empty()) {
        return;
    }
    width_ = world.width;
    height_ = world.height;
    cell_size_ = std::max(8, cell_size);

    const std::size_t total = static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_);
    water_mask_.assign(total, 0U);
    water_component_.assign(total, 0U);
    water_distance_.assign(total, 255U);
    province_ports_.assign(world.provinces.size(), {});

    const bool use_extra = (extra_land_mask != nullptr && extra_land_mask->size() == total);
    for (std::size_t i = 0; i < total; ++i) {
        const bool is_land_px = (world.land_mask[i] != 0U) ||
                                (use_extra && (*extra_land_mask)[i] != 0U);
        water_mask_[i] = is_land_px ? 0U : 1U;
    }

    // 1. Calcular cuencas de agua conexas (4-conectividad) y detectar mares cerrados.
    std::vector<std::uint32_t> comp_pixels(1U, 0U);
    std::vector<std::uint8_t> comp_touches_edge(1U, 0U);
    std::vector<std::uint32_t> queue;
    queue.reserve(total / 4U + 16U);

    constexpr int kDx4[4] = {1, -1, 0, 0};
    constexpr int kDy4[4] = {0, 0, 1, -1};

    std::uint32_t next_comp = 1U;
    for (int y = 0; y < height_; ++y) {
        for (int x = 0; x < width_; ++x) {
            const std::size_t idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) +
                                    static_cast<std::size_t>(x);
            if (water_mask_[idx] == 0U || water_component_[idx] != 0U) continue;

            queue.clear();
            queue.push_back(static_cast<std::uint32_t>(idx));
            water_component_[idx] = next_comp;
            std::uint32_t count = 0U;
            std::uint8_t touches_edge = 0U;

            std::size_t head = 0U;
            while (head < queue.size()) {
                const std::uint32_t cur = queue[head++];
                const int cx = static_cast<int>(cur % static_cast<std::uint32_t>(width_));
                const int cy = static_cast<int>(cur / static_cast<std::uint32_t>(width_));
                ++count;
                if (cx == 0 || cy == 0 || cx == width_ - 1 || cy == height_ - 1) {
                    touches_edge = 1U;
                }
                for (int d = 0; d < 4; ++d) {
                    const int nx = cx + kDx4[d];
                    const int ny = cy + kDy4[d];
                    if (nx < 0 || ny < 0 || nx >= width_ || ny >= height_) continue;
                    const std::size_t nidx = static_cast<std::size_t>(ny) * static_cast<std::size_t>(width_) +
                                             static_cast<std::size_t>(nx);
                    if (water_mask_[nidx] != 0U && water_component_[nidx] == 0U) {
                        water_component_[nidx] = next_comp;
                        queue.push_back(static_cast<std::uint32_t>(nidx));
                    }
                }
            }
            comp_pixels.push_back(count);
            comp_touches_edge.push_back(touches_edge);
            if (count > stats_.largest_basin_pixels) {
                stats_.largest_basin_pixels = count;
            }
            ++next_comp;
        }
    }
    stats_.water_basins = (next_comp > 1U) ? (next_comp - 1U) : 0U;

    std::vector<std::uint8_t> comp_is_closed(next_comp, 0U);
    for (std::uint32_t c = 1U; c < next_comp; ++c) {
        if (comp_touches_edge[c] == 0U &&
            comp_pixels[c] * 5U < stats_.largest_basin_pixels * 2U) {
            comp_is_closed[c] = 1U;
            ++stats_.closed_seas;
        }
    }

    // 2. Distancia exacta de píxeles de agua a la tierra más cercana (BFS 4-vecinos).
    queue.clear();
    for (std::size_t i = 0; i < total; ++i) {
        if (water_mask_[i] == 0U) {
            water_distance_[i] = 0U;
            queue.push_back(static_cast<std::uint32_t>(i));
        }
    }
    std::size_t head = 0U;
    while (head < queue.size()) {
        const std::uint32_t cur = queue[head++];
        const std::uint8_t cd = water_distance_[cur];
        if (cd >= 254U) continue;
        const int cx = static_cast<int>(cur % static_cast<std::uint32_t>(width_));
        const int cy = static_cast<int>(cur / static_cast<std::uint32_t>(width_));
        for (int d = 0; d < 4; ++d) {
            const int nx = cx + kDx4[d];
            const int ny = cy + kDy4[d];
            if (nx < 0 || ny < 0 || nx >= width_ || ny >= height_) continue;
            const std::size_t nidx = static_cast<std::size_t>(ny) * static_cast<std::size_t>(width_) +
                                     static_cast<std::size_t>(nx);
            if (water_distance_[nidx] > static_cast<std::uint8_t>(cd + 1U)) {
                water_distance_[nidx] = static_cast<std::uint8_t>(cd + 1U);
                queue.push_back(static_cast<std::uint32_t>(nidx));
            }
        }
    }

    // 3. Crear nodos de zona marítima por celda (gx, gy) y cuenca de agua conexa.
    //    Evita saltos entre dos mares separados por un istmo estrecho dentro de una celda.
    const int grid_w = (width_ + cell_size_ - 1) / cell_size_;
    const int grid_h = (height_ + cell_size_ - 1) / cell_size_;
    std::map<CellCompKey, std::uint32_t> cell_best_px;
    std::map<CellCompKey, std::uint8_t> cell_best_wd;
    std::map<CellCompKey, std::uint32_t> cell_node_map;

    for (int y = 0; y < height_; ++y) {
        const int gy = y / cell_size_;
        for (int x = 0; x < width_; ++x) {
            const std::size_t idx = static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) +
                                    static_cast<std::size_t>(x);
            const std::uint32_t comp = water_component_[idx];
            if (comp == 0U) continue;
            const int gx = x / cell_size_;
            const CellCompKey key{gx, gy, comp};
            const std::uint8_t wd = water_distance_[idx];
            auto it = cell_best_wd.find(key);
            if (it == cell_best_wd.end() || wd > it->second) {
                cell_best_wd[key] = wd;
                cell_best_px[key] = static_cast<std::uint32_t>(idx);
            }
        }
    }

    nodes_.reserve(cell_best_px.size() + world.provinces.size() * 2U);
    for (const auto& kv : cell_best_px) {
        const CellCompKey& key = kv.first;
        const std::uint32_t px_idx = kv.second;
        const int wx = static_cast<int>(px_idx % static_cast<std::uint32_t>(width_));
        const int wy = static_cast<int>(px_idx / static_cast<std::uint32_t>(width_));
        const std::uint8_t wd = water_distance_[px_idx];

        NavalNode n = {};
        n.id = static_cast<std::uint32_t>(nodes_.size());
        n.kind = NavalNodeKind::SeaZone;
        n.x = static_cast<float>(wx);
        n.y = static_cast<float>(wy);
        n.land_x = n.x;
        n.land_y = n.y;
        n.province_id = world::kNoProvince;
        n.water_component = key.comp;
        n.sea_zone_id = static_cast<std::uint16_t>(key.comp);
        n.water_distance = wd;
        n.is_strait = (wd <= kStraitMaxWaterDist);
        n.is_closed_sea = (key.comp < comp_is_closed.size()) && (comp_is_closed[key.comp] != 0U);
        nodes_.push_back(std::move(n));
        cell_node_map[key] = static_cast<std::uint32_t>(nodes_.size() - 1U);
        ++stats_.sea_nodes;
    }

    // 4. Conectar zonas marítimas adyacentes SOLO si comparten cuenca y agua pura supercover.
    std::vector<std::uint32_t> sea_nodes_only;
    sea_nodes_only.reserve(stats_.sea_nodes);
    for (const auto& kv : cell_node_map) {
        sea_nodes_only.push_back(kv.second);
        const CellCompKey& k = kv.first;
        const std::uint32_t u_id = kv.second;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0) continue;
                const int ngx = k.gx + dx;
                const int ngy = k.gy + dy;
                if (ngx < 0 || ngy < 0 || ngx >= grid_w || ngy >= grid_h) continue;
                const CellCompKey nk{ngx, ngy, k.comp};
                auto nit = cell_node_map.find(nk);
                if (nit == cell_node_map.end()) continue;
                const std::uint32_t v_id = nit->second;
                if (v_id <= u_id) continue;

                std::uint8_t min_wd = 255U;
                const int x0 = round_px(nodes_[u_id].x);
                const int y0 = round_px(nodes_[u_id].y);
                const int x1 = round_px(nodes_[v_id].x);
                const int y1 = round_px(nodes_[v_id].y);
                if (!segment_is_pure_water(x0, y0, x1, y1, &min_wd)) {
                    ++stats_.rejected_land_edges;
                    continue;
                }
                const float d = node_dist(nodes_[u_id], nodes_[v_id]);
                add_undirected_edge(u_id, v_id, d, min_wd <= kStraitMaxWaterDist);
            }
        }
    }

    // 4b. En canales/estrechos muy angostos donde el nodo óptimo de dos celdas contiguas no
    //     tiene línea directa, permitir puente de 2 celdas SOLO si ambos están en la misma cuenca
    //     y pasan la verificación exacta de agua pura.
    for (const auto& kv : cell_node_map) {
        const CellCompKey& k = kv.first;
        const std::uint32_t u_id = kv.second;
        if (nodes_[u_id].edges.size() >= 2U) continue;
        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                if (std::abs(dx) <= 1 && std::abs(dy) <= 1) continue;
                const int ngx = k.gx + dx;
                const int ngy = k.gy + dy;
                if (ngx < 0 || ngy < 0 || ngx >= grid_w || ngy >= grid_h) continue;
                const CellCompKey nk{ngx, ngy, k.comp};
                auto nit = cell_node_map.find(nk);
                if (nit == cell_node_map.end()) continue;
                const std::uint32_t v_id = nit->second;
                std::uint8_t min_wd = 255U;
                if (segment_is_pure_water(round_px(nodes_[u_id].x), round_px(nodes_[u_id].y),
                                          round_px(nodes_[v_id].x), round_px(nodes_[v_id].y),
                                          &min_wd)) {
                    const float d = node_dist(nodes_[u_id], nodes_[v_id]);
                    if (d <= static_cast<float>(cell_size_) * 2.9f) {
                        add_undirected_edge(u_id, v_id, d, min_wd <= kStraitMaxWaterDist);
                    }
                }
            }
        }
    }

    // 5. Crear puertos explícitos sobre agua para cada provincia costera y cada cuenca que toque.
    //    Así un istmo que toca dos mares distintos obtiene dos puertos separados y no "teletransporta".
    struct PortCandidate {
        int wx = 0;
        int wy = 0;
        int lx = 0;
        int ly = 0;
        float score = -1e9f;
    };

    for (std::size_t pi = 0; pi < world.provinces.size(); ++pi) {
        const world::Province& pr = world.provinces[pi];
        if (!pr.is_coastal) continue;

        std::unordered_map<std::uint32_t, PortCandidate> best_per_comp;
        const int minx = std::max(0, pr.min_x - 1);
        const int maxx = std::min(width_ - 1, pr.max_x + 1);
        const int miny = std::max(0, pr.min_y - 1);
        const int maxy = std::min(height_ - 1, pr.max_y + 1);

        for (int y = miny; y <= maxy; ++y) {
            for (int x = minx; x <= maxx; ++x) {
                if (world.province_at(x, y) != pr.id) continue;
                for (int d = 0; d < 4; ++d) {
                    const int nx = x + kDx4[d];
                    const int ny = y + kDy4[d];
                    if (!is_water(nx, ny)) continue;
                    const std::size_t nidx = static_cast<std::size_t>(ny) * static_cast<std::size_t>(width_) +
                                             static_cast<std::size_t>(nx);
                    const std::uint32_t comp = water_component_[nidx];
                    if (comp == 0U) continue;
                    // Preferir agua abierta conectada con ligero sesgo al centro costero provincial.
                    const float dist_center = std::hypot(static_cast<float>(nx) - pr.center_x,
                                                         static_cast<float>(ny) - pr.center_y);
                    const float wd = static_cast<float>(water_distance_[nidx]);
                    const float score = wd * 10.0f - dist_center * 0.25f;
                    auto it = best_per_comp.find(comp);
                    if (it == best_per_comp.end() || score > it->second.score) {
                        best_per_comp[comp] = PortCandidate{nx, ny, x, y, score};
                    }
                }
            }
        }

        // Respaldo para mapas reales donde el borde costero coincide con neighbor_land_mask.
        if (best_per_comp.empty()) {
            float best_d2 = 1e9f;
            PortCandidate best_fb = {};
            std::uint32_t best_comp = 0U;
            for (int y = miny; y <= maxy; ++y) {
                for (int x = minx; x <= maxx; ++x) {
                    if (world.province_at(x, y) != pr.id) continue;
                    for (int oy = -4; oy <= 4; ++oy) {
                        for (int ox = -4; ox <= 4; ++ox) {
                            const int nx = x + ox;
                            const int ny = y + oy;
                            if (!is_water(nx, ny)) continue;
                            const float d2 = static_cast<float>(ox * ox + oy * oy);
                            if (d2 < best_d2) {
                                best_d2 = d2;
                                best_fb = PortCandidate{nx, ny, x, y, -d2};
                                best_comp = water_component_at(nx, ny);
                            }
                        }
                    }
                }
            }
            if (best_comp != 0U) {
                best_per_comp[best_comp] = best_fb;
            }
        }

        for (const auto& kv : best_per_comp) {
            const std::uint32_t comp = kv.first;
            PortCandidate pc = kv.second;

            // Desplazar el punto de fondeo del puerto hacia aguas más despejadas (<= 7 px)
            // para que los buques floten íntegramente sobre el mar sin pisar el borde terrestre.
            const int base_wx = pc.wx;
            const int base_wy = pc.wy;
            std::uint8_t best_wd = water_distance_[static_cast<std::size_t>(base_wy) * static_cast<std::size_t>(width_) +
                                                   static_cast<std::size_t>(base_wx)];
            int best_ox = base_wx;
            int best_oy = base_wy;
            float best_score = static_cast<float>(best_wd) * 10.0f;
            for (int oy = -7; oy <= 7; ++oy) {
                for (int ox = -7; ox <= 7; ++ox) {
                    const int dist2 = ox * ox + oy * oy;
                    if (dist2 == 0 || dist2 > 49) continue;
                    const int tx = base_wx + ox;
                    const int ty = base_wy + oy;
                    if (!is_water(tx, ty) || water_component_at(tx, ty) != comp) continue;
                    const std::uint8_t wd = water_distance_[static_cast<std::size_t>(ty) * static_cast<std::size_t>(width_) +
                                                            static_cast<std::size_t>(tx)];
                    if (wd <= best_wd) continue;
                    if (!segment_is_pure_water(base_wx, base_wy, tx, ty)) continue;
                    const float sc = static_cast<float>(std::min<int>(wd, 7)) * 10.0f -
                                     std::sqrt(static_cast<float>(dist2)) * 1.8f;
                    if (sc > best_score) {
                        best_score = sc;
                        best_wd = wd;
                        best_ox = tx;
                        best_oy = ty;
                    }
                }
            }
            pc.wx = best_ox;
            pc.wy = best_oy;

            NavalNode pn = {};
            pn.id = static_cast<std::uint32_t>(nodes_.size());
            pn.kind = NavalNodeKind::Port;
            pn.x = static_cast<float>(pc.wx);
            pn.y = static_cast<float>(pc.wy);
            pn.land_x = static_cast<float>(pc.lx);
            pn.land_y = static_cast<float>(pc.ly);
            pn.province_id = pr.id;
            pn.water_component = comp;
            pn.sea_zone_id = static_cast<std::uint16_t>(comp);
            pn.water_distance = water_distance_[static_cast<std::size_t>(pc.wy) * static_cast<std::size_t>(width_) +
                                                static_cast<std::size_t>(pc.wx)];
            pn.is_strait = (pn.water_distance <= kStraitMaxWaterDist);
            pn.is_closed_sea = (comp < comp_is_closed.size()) && (comp_is_closed[comp] != 0U);
            const std::uint32_t port_id = pn.id;
            nodes_.push_back(std::move(pn));
            province_ports_[pi].push_back(port_id);
            ++stats_.port_nodes;

            // Conectar este puerto con los nodos marítimos más cercanos de la misma cuenca
            // y con línea de visión pura sobre agua.
            std::vector<std::pair<float, std::uint32_t>> cands;
            const float max_link_dist = static_cast<float>(cell_size_) * 3.2f;
            for (std::uint32_t sid : sea_nodes_only) {
                if (nodes_[sid].water_component != comp) continue;
                const float d = node_dist(nodes_[port_id], nodes_[sid]);
                if (d <= max_link_dist) {
                    cands.push_back({d, sid});
                }
            }
            std::sort(cands.begin(), cands.end());

            int connected = 0;
            for (const auto& [d, sid] : cands) {
                std::uint8_t min_wd = 255U;
                if (!segment_is_pure_water(pc.wx, pc.wy,
                                           round_px(nodes_[sid].x), round_px(nodes_[sid].y),
                                           &min_wd)) {
                    ++stats_.rejected_land_edges;
                    continue;
                }
                add_undirected_edge(port_id, sid, d, min_wd <= kStraitMaxWaterDist);
                if (++connected >= 4) break;
            }

            // Respaldo: si ningún nodo cercano tuvo línea recta, buscar el nodo más cercano
            // de toda la cuenca con línea pura de agua.
            if (connected == 0) {
                std::vector<std::pair<float, std::uint32_t>> all_cands;
                for (std::uint32_t sid : sea_nodes_only) {
                    if (nodes_[sid].water_component != comp) continue;
                    all_cands.push_back({node_dist(nodes_[port_id], nodes_[sid]), sid});
                }
                std::sort(all_cands.begin(), all_cands.end());
                for (const auto& [d, sid] : all_cands) {
                    std::uint8_t min_wd = 255U;
                    if (segment_is_pure_water(pc.wx, pc.wy,
                                              round_px(nodes_[sid].x), round_px(nodes_[sid].y),
                                              &min_wd)) {
                        add_undirected_edge(port_id, sid, d, min_wd <= kStraitMaxWaterDist);
                        break;
                    }
                }
            }
        }
    }

    // 6. Permitir también conexión directa entre puertos adyacentes si el agua es pura y corta.
    for (std::size_t i = 0; i < nodes_.size(); ++i) {
        if (nodes_[i].kind != NavalNodeKind::Port) continue;
        for (std::size_t j = i + 1U; j < nodes_.size(); ++j) {
            if (nodes_[j].kind != NavalNodeKind::Port) continue;
            if (nodes_[i].water_component != nodes_[j].water_component) continue;
            const float d = node_dist(nodes_[i], nodes_[j]);
            if (d > static_cast<float>(cell_size_) * 2.2f) continue;
            std::uint8_t min_wd = 255U;
            if (segment_is_pure_water(round_px(nodes_[i].x), round_px(nodes_[i].y),
                                      round_px(nodes_[j].x), round_px(nodes_[j].y),
                                      &min_wd)) {
                add_undirected_edge(static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(j),
                                    d, min_wd <= kStraitMaxWaterDist);
            }
        }
    }
}

const std::vector<std::uint32_t>& NavalGraph::ports_for_province(
    std::uint16_t province_id) const noexcept {
    if (province_id >= province_ports_.size()) {
        return empty_ports_;
    }
    return province_ports_[province_id];
}

std::uint32_t NavalGraph::primary_port_for_province(std::uint16_t province_id) const noexcept {
    const auto& ports = ports_for_province(province_id);
    if (ports.empty()) return kInvalidNavalNode;
    std::uint32_t best = ports[0];
    std::size_t best_deg = nodes_[best].edges.size();
    bool best_open = !nodes_[best].is_closed_sea;
    for (std::size_t i = 1U; i < ports.size(); ++i) {
        const NavalNode& n = nodes_[ports[i]];
        const bool is_open = !n.is_closed_sea;
        if ((is_open && !best_open) || (is_open == best_open && n.edges.size() > best_deg)) {
            best = n.id;
            best_deg = n.edges.size();
            best_open = is_open;
        }
    }
    return best;
}

std::uint32_t NavalGraph::nearest_node_to_water(
    float wx,
    float wy,
    float max_dist_px) const noexcept {
    const int ix = round_px(wx);
    const int iy = round_px(wy);
    if (!is_water(ix, iy)) {
        return kInvalidNavalNode;
    }
    const std::uint32_t comp = water_component_at(ix, iy);
    std::uint32_t best = kInvalidNavalNode;
    float best_d = max_dist_px;
    for (const NavalNode& n : nodes_) {
        if (n.water_component != comp) continue;
        const float d = std::hypot(n.x - wx, n.y - wy);
        if (d < best_d) {
            if (segment_is_pure_water(ix, iy, round_px(n.x), round_px(n.y))) {
                best_d = d;
                best = n.id;
            }
        }
    }
    return best;
}

bool NavalGraph::find_path_nodes(
    std::uint32_t start_node,
    std::uint32_t goal_node,
    std::vector<std::uint32_t>& out_path,
    float& out_distance_px) const {
    out_path.clear();
    out_distance_px = 0.0f;
    if (start_node >= nodes_.size() || goal_node >= nodes_.size()) {
        return false;
    }
    if (nodes_[start_node].water_component != nodes_[goal_node].water_component) {
        return false;
    }
    if (start_node == goal_node) {
        out_path.push_back(start_node);
        return validate_path(out_path);
    }

    const std::size_t n = nodes_.size();
    std::vector<float> g_score(n, std::numeric_limits<float>::infinity());
    std::vector<std::uint32_t> parent(n, kInvalidNavalNode);
    using QNode = std::pair<float, std::uint32_t>;
    std::priority_queue<QNode, std::vector<QNode>, std::greater<QNode>> open;

    g_score[start_node] = 0.0f;
    open.push({node_dist(nodes_[start_node], nodes_[goal_node]), start_node});

    while (!open.empty()) {
        const auto [f, u] = open.top();
        open.pop();
        if (u == goal_node) break;
        const float cur_h = node_dist(nodes_[u], nodes_[goal_node]);
        if (f > g_score[u] + cur_h + 0.01f) continue;

        for (const NavalEdge& e : nodes_[u].edges) {
            const float ng = g_score[u] + e.distance_px;
            if (ng < g_score[e.to]) {
                g_score[e.to] = ng;
                parent[e.to] = u;
                open.push({ng + node_dist(nodes_[e.to], nodes_[goal_node]), e.to});
            }
        }
    }

    if (!std::isfinite(g_score[goal_node])) {
        return false;
    }

    std::uint32_t cur = goal_node;
    while (cur != kInvalidNavalNode) {
        out_path.push_back(cur);
        if (cur == start_node) break;
        cur = parent[cur];
    }
    std::reverse(out_path.begin(), out_path.end());
    if (out_path.empty() || out_path.front() != start_node) {
        out_path.clear();
        return false;
    }
    if (!validate_path(out_path)) {
        out_path.clear();
        return false;
    }
    out_distance_px = g_score[goal_node];
    return true;
}

bool NavalGraph::find_path_to_province(
    std::uint32_t start_node,
    std::uint16_t dest_province,
    std::vector<std::uint32_t>& out_path,
    float& out_distance_px) const {
    out_path.clear();
    out_distance_px = 0.0f;
    const auto& goals = ports_for_province(dest_province);
    if (goals.empty() || start_node >= nodes_.size()) {
        return false;
    }

    float best_d = std::numeric_limits<float>::infinity();
    std::vector<std::uint32_t> best_path;
    for (std::uint32_t g : goals) {
        std::vector<std::uint32_t> cand;
        float cd = 0.0f;
        if (find_path_nodes(start_node, g, cand, cd) && cd < best_d) {
            best_d = cd;
            best_path = std::move(cand);
        }
    }
    if (best_path.empty()) {
        return false;
    }
    out_path = std::move(best_path);
    out_distance_px = best_d;
    return true;
}

bool NavalGraph::find_path_between_provinces(
    std::uint16_t from_province,
    std::uint16_t to_province,
    std::vector<std::uint32_t>& out_path,
    float& out_distance_px) const {
    out_path.clear();
    out_distance_px = 0.0f;
    const auto& starts = ports_for_province(from_province);
    if (starts.empty()) return false;

    float best_d = std::numeric_limits<float>::infinity();
    std::vector<std::uint32_t> best_path;
    for (std::uint32_t s : starts) {
        std::vector<std::uint32_t> cand;
        float cd = 0.0f;
        if (find_path_to_province(s, to_province, cand, cd) && cd < best_d) {
            best_d = cd;
            best_path = std::move(cand);
        }
    }
    if (best_path.empty()) return false;
    out_path = std::move(best_path);
    out_distance_px = best_d;
    return true;
}

bool NavalGraph::validate_path(const std::vector<std::uint32_t>& path) const noexcept {
    if (path.empty()) return false;
    for (std::size_t i = 0; i < path.size(); ++i) {
        const NavalNode* a = node(path[i]);
        if (a == nullptr || !is_water(round_px(a->x), round_px(a->y))) {
            return false;
        }
        if (i + 1U < path.size()) {
            const NavalNode* b = node(path[i + 1U]);
            if (b == nullptr || a->water_component != b->water_component) {
                return false;
            }
            if (!segment_is_pure_water(round_px(a->x), round_px(a->y),
                                       round_px(b->x), round_px(b->y))) {
                return false;
            }
        }
    }
    return true;
}

std::uint64_t NavalGraph::compute_checksum() const noexcept {
    std::uint64_t h = 14695981039346656037ULL;
    h = fnv1a_u64(h, nodes_.size());
    h = fnv1a_u64(h, stats_.total_edges);
    h = fnv1a_u64(h, stats_.port_nodes);
    for (const NavalNode& n : nodes_) {
        h = fnv1a_u64(h, n.id);
        h = fnv1a_u64(h, static_cast<std::uint64_t>(n.kind));
        h = fnv1a_u64(h, static_cast<std::uint64_t>(round_px(n.x)));
        h = fnv1a_u64(h, static_cast<std::uint64_t>(round_px(n.y)));
        h = fnv1a_u64(h, n.water_component);
        h = fnv1a_u64(h, n.edges.size());
    }
    return h;
}

} // namespace engine::military
