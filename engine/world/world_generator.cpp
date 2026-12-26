#include "engine/world/world_generator.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <queue>
#include <string>

#include "engine/platform/platform.hpp"
#include "engine/world/rng_noise.hpp"

namespace engine::world {
namespace {

constexpr int kDir4X[4] = {1, -1, 0, 0};
constexpr int kDir4Y[4] = {0, 0, 1, -1};

inline std::size_t cell_index(int x, int y, int width) noexcept {
    return static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
           static_cast<std::size_t>(x);
}

inline float clampf(float v, float lo, float hi) noexcept {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

inline std::uint8_t clamp_u8(int v) noexcept {
    return static_cast<std::uint8_t>((v < 0) ? 0 : ((v > 255) ? 255 : v));
}

inline graphics::Color adjust_color(graphics::Color c, int delta) noexcept {
    return graphics::Color{
        clamp_u8(static_cast<int>(c.r) + delta),
        clamp_u8(static_cast<int>(c.g) + delta),
        clamp_u8(static_cast<int>(c.b) + delta),
        c.a
    };
}

inline graphics::Color mix_color(graphics::Color a, graphics::Color b, float t) noexcept {
    const float inv = 1.0f - t;
    return graphics::Color{
        clamp_u8(static_cast<int>(static_cast<float>(a.r) * inv + static_cast<float>(b.r) * t)),
        clamp_u8(static_cast<int>(static_cast<float>(a.g) * inv + static_cast<float>(b.g) * t)),
        clamp_u8(static_cast<int>(static_cast<float>(a.b) * inv + static_cast<float>(b.b) * t)),
        255
    };
}

/// Checks if a province subset belonging to `nation_id` forms a single connected graph component.
bool is_nation_connected(const WorldMap& world, std::uint8_t nation_id, std::uint16_t exclude_pid = kNoProvince) noexcept {
    std::vector<std::uint8_t> visited(world.provinces.size(), 0U);
    int total = 0;
    std::uint16_t start = kNoProvince;

    for (const Province& p : world.provinces) {
        if (p.nation_id == nation_id && p.id != exclude_pid && p.area_pixels > 0) {
            if (start == kNoProvince) {
                start = p.id;
            }
            ++total;
        }
    }

    if (total <= 1) {
        return true;
    }

    std::vector<std::uint16_t> stack;
    stack.reserve(static_cast<std::size_t>(total));
    stack.push_back(start);
    visited[start] = 1U;
    int reached = 0;

    while (!stack.empty()) {
        const std::uint16_t cur = stack.back();
        stack.pop_back();
        ++reached;
        for (const ProvinceNeighbor& n : world.provinces[cur].neighbors) {
            if (n.province_id == exclude_pid || visited[n.province_id] != 0) {
                continue;
            }
            if (world.provinces[n.province_id].nation_id == nation_id) {
                visited[n.province_id] = 1U;
                stack.push_back(n.province_id);
            }
        }
    }

    return reached == total;
}

/// Rebuilds `nation.provinces`, `nation.center_x/y`, and `nation.total_area` from province ownership.
void rebuild_nation_summaries(WorldMap& world) noexcept {
    for (Nation& nation : world.nations) {
        nation.provinces.clear();
        nation.total_area = 0;
        nation.center_x = 0.0f;
        nation.center_y = 0.0f;
    }

    for (const Province& p : world.provinces) {
        if (p.nation_id >= world.nations.size() || p.area_pixels == 0) {
            continue;
        }
        Nation& nation = world.nations[p.nation_id];
        nation.provinces.push_back(p.id);
        nation.total_area += p.area_pixels;
        nation.center_x += p.center_x * static_cast<float>(p.area_pixels);
        nation.center_y += p.center_y * static_cast<float>(p.area_pixels);
    }

    for (Nation& nation : world.nations) {
        if (nation.total_area > 0) {
            const float inv = 1.0f / static_cast<float>(nation.total_area);
            nation.center_x *= inv;
            nation.center_y *= inv;
        }
    }
}

/// Computes deterministic province names from European-inspired phonetic syllables.
std::string generate_province_name(DeterministicRng& rng, std::uint16_t id) {
    static constexpr const char* kPrefixes[] = {
        "Al", "Br", "Ca", "Dr", "El", "Fa", "Gr", "Ha", "Ko", "Lo",
        "Ma", "No", "Os", "Pr", "Ra", "So", "Ta", "Ul", "Va", "We"
    };
    static constexpr const char* kMiddles[] = {
        "en", "ar", "ol", "an", "er", "in", "or", "ul", "av", "el",
        "is", "on", "ur", "ad", "ek", "im"
    };
    static constexpr const char* kSuffixes[] = {
        "ia", "mark", "burg", "ia", "ov", "en", "feld", "lund", "stein", "grad",
        "land", "heim", "dor", "port", "ia", "gard"
    };

    const char* p = kPrefixes[rng.next_bounded(static_cast<std::uint32_t>(sizeof(kPrefixes) / sizeof(kPrefixes[0])))];
    const char* m = kMiddles[rng.next_bounded(static_cast<std::uint32_t>(sizeof(kMiddles) / sizeof(kMiddles[0])))];
    const char* s = kSuffixes[(id + rng.next_bounded(16U)) % static_cast<std::uint32_t>(sizeof(kSuffixes) / sizeof(kSuffixes[0]))];
    return std::string(p) + m + s;
}

/// Initializes the 6 requested European-inspired nations with muted cartographic colors.
void init_default_nations(std::vector<Nation>& nations) {
    nations.clear();
    nations.reserve(kNationCount);

    struct NationDef {
        const char* name;
        graphics::Color fill;
        graphics::Color accent;
    };

    static constexpr NationDef kDefs[kNationCount] = {
        {"Albion",  {86, 122, 134, 255}, {122, 158, 170, 255}}, // Maritime steel-teal
        {"Varenia", {143, 86, 82, 255},  {178, 118, 112, 255}}, // Dusty burgundy-rose
        {"Dravik",  {78, 112, 88, 255},  {112, 148, 120, 255}}, // Cool pine slate-green
        {"Solmark", {166, 140, 80, 255}, {198, 174, 112, 255}}, // Muted brass ochre
        {"Ostland", {109, 120, 73, 255}, {142, 154, 102, 255}}, // Olive-drab khaki
        {"Meridia", {158, 111, 74, 255}, {190, 142, 104, 255}}  // Warm terracotta-sand
    };

    for (std::uint8_t i = 0; i < kNationCount; ++i) {
        Nation nation = {};
        nation.id = i;
        nation.name = kDefs[i].name;
        nation.color = kDefs[i].fill;
        nation.accent_color = kDefs[i].accent;
        nations.push_back(nation);
    }
}

/// Removes disconnected fragments of any province by keeping its largest 4-connected component
/// and reassigning orphan fragments to the adjacent valid province with longest contact.
void repair_disconnected_provinces(WorldMap& world) noexcept {
    const int w = world.width;
    const int h = world.height;
    const std::size_t total = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);

    std::vector<std::uint8_t> visited(total, 0U);
    std::vector<std::size_t> queue;
    queue.reserve(1024);

    // Track per-province components.
    struct Comp {
        std::size_t start = 0;
        std::size_t size = 0;
    };

    std::vector<std::vector<Comp>> comps(static_cast<std::size_t>(std::max(1, world.params.target_provinces)) + 16U);
    std::uint16_t max_pid = 0;

    for (std::size_t idx = 0; idx < total; ++idx) {
        const std::uint16_t pid = world.province_map[idx];
        if (pid == kNoProvince || visited[idx] != 0) {
            continue;
        }
        if (pid > max_pid) {
            max_pid = pid;
        }
        if (pid >= comps.size()) {
            comps.resize(static_cast<std::size_t>(pid) + 16);
        }

        queue.clear();
        queue.push_back(idx);
        visited[idx] = 1U;
        std::size_t qhead = 0;

        while (qhead < queue.size()) {
            const std::size_t cur = queue[qhead++];
            const int cx = static_cast<int>(cur % static_cast<std::size_t>(w));
            const int cy = static_cast<int>(cur / static_cast<std::size_t>(w));
            for (int d = 0; d < 4; ++d) {
                const int nx = cx + kDir4X[d];
                const int ny = cy + kDir4Y[d];
                if (nx < 0 || ny < 0 || nx >= w || ny >= h) {
                    continue;
                }
                const std::size_t nidx = cell_index(nx, ny, w);
                if (visited[nidx] == 0 && world.province_map[nidx] == pid) {
                    visited[nidx] = 1U;
                    queue.push_back(nidx);
                }
            }
        }

        comps[pid].push_back(Comp{idx, queue.size()});
    }

    // Mark every pixel inside orphan (non-largest) components as temporarily unassigned.
    std::vector<std::size_t> orphan_pixels;
    std::fill(visited.begin(), visited.end(), 0U);

    for (std::uint16_t pid = 0; pid <= max_pid && pid < comps.size(); ++pid) {
        if (comps[pid].size() <= 1) {
            continue;
        }
        std::size_t best = 0;
        for (std::size_t i = 1; i < comps[pid].size(); ++i) {
            if (comps[pid][i].size > comps[pid][best].size) {
                best = i;
            }
        }
        for (std::size_t i = 0; i < comps[pid].size(); ++i) {
            if (i == best) {
                continue;
            }
            queue.clear();
            queue.push_back(comps[pid][i].start);
            visited[comps[pid][i].start] = 1U;
            std::size_t qhead = 0;
            while (qhead < queue.size()) {
                const std::size_t cur = queue[qhead++];
                orphan_pixels.push_back(cur);
                const int cx = static_cast<int>(cur % static_cast<std::size_t>(w));
                const int cy = static_cast<int>(cur / static_cast<std::size_t>(w));
                for (int d = 0; d < 4; ++d) {
                    const int nx = cx + kDir4X[d];
                    const int ny = cy + kDir4Y[d];
                    if (nx < 0 || ny < 0 || nx >= w || ny >= h) {
                        continue;
                    }
                    const std::size_t nidx = cell_index(nx, ny, w);
                    if (visited[nidx] == 0 && world.province_map[nidx] == pid) {
                        visited[nidx] = 1U;
                        queue.push_back(nidx);
                    }
                }
            }
        }
    }

    // Flood-reassign orphan pixels from adjacent valid provinces iteratively.
    std::vector<std::uint16_t> original_pid(orphan_pixels.size());
    for (std::size_t i = 0; i < orphan_pixels.size(); ++i) {
        original_pid[i] = world.province_map[orphan_pixels[i]];
        world.province_map[orphan_pixels[i]] = kNoProvince;
    }

    bool changed = true;
    int safety_passes = 0;
    while (changed && safety_passes < 256) {
        changed = false;
        ++safety_passes;
        for (std::size_t i = 0; i < orphan_pixels.size(); ++i) {
            const std::size_t idx = orphan_pixels[i];
            if (world.province_map[idx] != kNoProvince) {
                continue;
            }
            const int cx = static_cast<int>(idx % static_cast<std::size_t>(w));
            const int cy = static_cast<int>(idx / static_cast<std::size_t>(w));
            std::uint16_t neighbor_pick = kNoProvince;
            for (int d = 0; d < 4; ++d) {
                const int nx = cx + kDir4X[d];
                const int ny = cy + kDir4Y[d];
                if (nx < 0 || ny < 0 || nx >= w || ny >= h) {
                    continue;
                }
                const std::uint16_t npid = world.province_map[cell_index(nx, ny, w)];
                if (npid != kNoProvince) {
                    neighbor_pick = npid;
                    break;
                }
            }
            if (neighbor_pick != kNoProvince) {
                world.province_map[idx] = neighbor_pick;
                changed = true;
            }
        }
    }

    // Any remaining orphan fragment belongs to a detached island with zero touching
    // neighbor provinces. Assign each connected island fragment a fresh unique province ID
    // so every province is mathematically guaranteed to be 100% connected.
    std::uint16_t next_pid = static_cast<std::uint16_t>(max_pid + 1);
    for (std::size_t i = 0; i < orphan_pixels.size(); ++i) {
        const std::size_t start_idx = orphan_pixels[i];
        if (world.province_map[start_idx] != kNoProvince) {
            continue;
        }
        const std::uint16_t target_orig = original_pid[i];
        const std::uint16_t fresh_pid = next_pid++;

        queue.clear();
        queue.push_back(start_idx);
        world.province_map[start_idx] = fresh_pid;
        std::size_t qhead = 0;
        while (qhead < queue.size()) {
            const std::size_t cur = queue[qhead++];
            const int cx = static_cast<int>(cur % static_cast<std::size_t>(w));
            const int cy = static_cast<int>(cur / static_cast<std::size_t>(w));
            for (int d = 0; d < 4; ++d) {
                const int nx = cx + kDir4X[d];
                const int ny = cy + kDir4Y[d];
                if (nx < 0 || ny < 0 || nx >= w || ny >= h) {
                    continue;
                }
                const std::size_t nidx = cell_index(nx, ny, w);
                if (world.province_map[nidx] == kNoProvince &&
                    world.land_mask[nidx] != 0 &&
                    world.landmass_id[nidx] == world.landmass_id[start_idx]) {
                    world.province_map[nidx] = fresh_pid;
                    queue.push_back(nidx);
                }
            }
        }
        (void)target_orig;
    }
}

/// Counts disconnected 4-connected components inside each province ID.
int count_disconnected_provinces(const WorldMap& world) noexcept {
    const int w = world.width;
    const int h = world.height;
    const std::size_t total = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    std::vector<std::uint8_t> visited(total, 0U);
    std::vector<std::uint8_t> seen_pid(world.provinces.size(), 0U);
    std::vector<std::size_t> queue;
    queue.reserve(512);

    int disconnected = 0;
    for (std::size_t idx = 0; idx < total; ++idx) {
        const std::uint16_t pid = world.province_map[idx];
        if (pid == kNoProvince || pid >= world.provinces.size() || visited[idx] != 0) {
            continue;
        }
        if (seen_pid[pid] != 0) {
            ++disconnected;
        }
        seen_pid[pid] = 1U;

        queue.clear();
        queue.push_back(idx);
        visited[idx] = 1U;
        std::size_t qhead = 0;
        while (qhead < queue.size()) {
            const std::size_t cur = queue[qhead++];
            const int cx = static_cast<int>(cur % static_cast<std::size_t>(w));
            const int cy = static_cast<int>(cur / static_cast<std::size_t>(w));
            for (int d = 0; d < 4; ++d) {
                const int nx = cx + kDir4X[d];
                const int ny = cy + kDir4Y[d];
                if (nx < 0 || ny < 0 || nx >= w || ny >= h) {
                    continue;
                }
                const std::size_t nidx = cell_index(nx, ny, w);
                if (visited[nidx] == 0 && world.province_map[nidx] == pid) {
                    visited[nidx] = 1U;
                    queue.push_back(nidx);
                }
            }
        }
    }
    return disconnected;
}

} // namespace

core::Error stage_generate_continent(const GenerationParams& params, WorldMap& world) noexcept {
    if (params.width < 64 || params.height < 64) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "World dimensions too small");
    }

    world.params = params;
    world.width = params.width;
    world.height = params.height;

    const std::size_t total = static_cast<std::size_t>(params.width) * static_cast<std::size_t>(params.height);
    world.elevation.assign(total, 0.0f);
    world.land_mask.assign(total, 0U);
    world.landmass_id.assign(total, 0U);
    world.water_distance.assign(total, 255U);
    world.province_map.assign(total, kNoProvince);

    DeterministicRng rng(params.seed ^ 0xA24BAED4963EE407ULL);
    const Noise2D noise_base(rng.next_u32());
    const Noise2D noise_warp_x(rng.next_u32());
    const Noise2D noise_warp_y(rng.next_u32());
    const Noise2D noise_detail(rng.next_u32());

    // Smooth polynomial minimum for blending overlapping continental lobes without sharp creases.
    auto smooth_min = [](float a, float b, float k) noexcept -> float {
        const float h = clampf(0.5f + 0.5f * (b - a) / k, 0.0f, 1.0f);
        return (b * (1.0f - h) + a * h) - k * h * (1.0f - h);
    };

    struct Lobe {
        float x;
        float y;
        float inv_rx;
        float inv_ry;
    };

    // Five asymmetric overlapping continental lobes (west cape, north-west massif, central
    // heartland, southern peninsula, eastern body). Varied offsets per seed prevent repeated
    // silhouettes while keeping a connected European-style landmass.
    const bool flip_tilt = (rng.next_u32() & 1U) != 0;
    const float tilt = flip_tilt ? -1.0f : 1.0f;
    const Lobe lobes[5] = {
        {rng.next_range(-0.56f, -0.34f), rng.next_range(-0.24f, 0.24f) + 0.08f * tilt,
         rng.next_range(1.75f, 2.25f), rng.next_range(1.42f, 1.90f)},
        {rng.next_range(-0.28f, 0.04f), rng.next_range(-0.34f, -0.06f),
         rng.next_range(1.48f, 1.92f), rng.next_range(1.30f, 1.68f)},
        {rng.next_range(-0.08f, 0.16f), rng.next_range(-0.10f, 0.16f),
         rng.next_range(1.28f, 1.65f), rng.next_range(1.25f, 1.62f)},
        {rng.next_range(-0.22f, 0.22f), rng.next_range(0.08f, 0.36f),
         rng.next_range(1.62f, 2.15f), rng.next_range(1.42f, 1.88f)},
        {rng.next_range(0.28f, 0.54f), rng.next_range(-0.26f, 0.22f) - 0.06f * tilt,
         rng.next_range(1.48f, 1.92f), rng.next_range(1.28f, 1.72f)},
    };

    // Two opposing coastal gulfs opening toward the outer ocean edges so seas form sweeping
    // bays/peninsulas rather than isolated square puddles, plus one smaller flanking cove.
    const bool gulf_south = (rng.next_u32() & 1U) != 0;
    const float gulf_x = rng.next_range(-0.30f, 0.24f);
    const float gulf_y = gulf_south ? rng.next_range(0.50f, 0.72f) : rng.next_range(-0.72f, -0.50f);
    const float gulf_rx = rng.next_range(0.22f, 0.32f);
    const float gulf_ry = rng.next_range(0.32f, 0.44f);

    const float bay_x = rng.next_range(-0.46f, 0.44f);
    const float bay_y = gulf_south ? rng.next_range(-0.78f, -0.54f) : rng.next_range(0.54f, 0.78f);
    const float bay_rx = rng.next_range(0.18f, 0.28f);
    const float bay_ry = rng.next_range(0.26f, 0.38f);

    const bool cove_west = (rng.next_u32() & 1U) != 0;
    const float cove_x = cove_west ? rng.next_range(-0.88f, -0.66f) : rng.next_range(0.66f, 0.88f);
    const float cove_y = rng.next_range(-0.34f, 0.34f);
    const float cove_rx = rng.next_range(0.18f, 0.28f);
    const float cove_ry = rng.next_range(0.22f, 0.34f);

    const float aspect = static_cast<float>(params.width) / static_cast<float>(params.height);
    const float inv_w = 1.0f / static_cast<float>(params.width);
    const float inv_h = 1.0f / static_cast<float>(params.height);

    for (int y = 0; y < params.height; ++y) {
        const float v = (static_cast<float>(y) + 0.5f) * inv_h;
        const float ny = (v - 0.5f) * 2.0f;

        for (int x = 0; x < params.width; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) * inv_w;
            const float nx = (u - 0.5f) * 2.0f;

            // Domain warp coordinates before evaluating continental shape & noise.
            const float freq = params.continent_frequency;
            const float wx = noise_warp_x.fbm(nx * freq * 0.65f + 1.7f, ny * freq * 0.65f + 9.2f, 3);
            const float wy = noise_warp_y.fbm(nx * freq * 0.65f + 8.3f, ny * freq * 0.65f + 2.8f, 3);

            const float sx = nx * aspect * 0.56f + wx * params.coast_warp_strength * 0.68f;
            const float sy = ny * 0.96f + wy * params.coast_warp_strength * 0.68f;

            const float base = noise_base.fbm(sx * freq * 0.78f, sy * freq * 0.78f, 4, 2.08f, 0.52f);
            const float ridge = noise_detail.ridged_fbm(sx * freq * 1.50f + 4.1f, sy * freq * 1.50f - 3.7f, 3);

            // Warp the envelope lookup coordinates so outer coastlines curve into natural capes & bays.
            const float wnx = nx + wx * (params.coast_warp_strength * 0.34f);
            const float wny = ny + wy * (params.coast_warp_strength * 0.38f);

            float min_dist = 10.0f;
            for (int i = 0; i < 5; ++i) {
                const float dx = (wnx - lobes[i].x) * lobes[i].inv_rx;
                const float dy = (wny - lobes[i].y) * lobes[i].inv_ry;
                const float d = std::sqrt(dx * dx + dy * dy);
                min_dist = (i == 0) ? d : smooth_min(min_dist, d, 0.28f);
            }

            float mask = 1.0f - clampf(std::pow(min_dist, 1.18f) * 0.66f, 0.0f, 1.45f);

            // Soft elliptical ocean frame ONLY near the extreme outer rim (no flat rectangular edges).
            const float rx = nx / 0.96f;
            const float ry = ny / 0.94f;
            const float r_ell = std::sqrt(rx * rx + ry * ry);
            const float rim_t = clampf((r_ell - 0.78f) / 0.22f, 0.0f, 1.0f);
            const float rim_fade = 1.0f - rim_t * rim_t * (3.0f - 2.0f * rim_t);
            mask *= rim_fade;

            // Carve primary open gulf, opposing bay, and flanking western/eastern cove.
            const float gx = (nx + wx * 0.16f - gulf_x) / gulf_rx;
            const float gy = (ny + wy * 0.16f - gulf_y) / gulf_ry;
            const float gdist = gx * gx + gy * gy;
            if (gdist < 1.0f) {
                const float carve = (1.0f - gdist) * (1.0f - gdist);
                mask -= carve * (params.gulf_strength * 1.18f);
            }

            const float bx = (nx + wy * 0.16f - bay_x) / bay_rx;
            const float by = (ny + wx * 0.16f - bay_y) / bay_ry;
            const float bdist = bx * bx + by * by;
            if (bdist < 1.0f) {
                const float carve = (1.0f - bdist) * (1.0f - bdist);
                mask -= carve * (params.gulf_strength * 0.96f);
            }

            const float cx = (nx + wx * 0.14f - cove_x) / cove_rx;
            const float cy = (ny + wy * 0.14f - cove_y) / cove_ry;
            const float cdist = cx * cx + cy * cy;
            if (cdist < 1.0f) {
                const float carve = (1.0f - cdist) * (1.0f - cdist);
                mask -= carve * (params.gulf_strength * 0.80f);
            }

            const float noise_term = (base * 0.5f + 0.5f) * 0.68f + ridge * 0.22f;
            const float elevation = clampf(mask * 0.92f + noise_term * 0.42f - 0.14f, 0.0f, 1.0f);

            const std::size_t idx = cell_index(x, y, params.width);
            world.elevation[idx] = elevation;
            world.land_mask[idx] = (elevation >= params.sea_level) ? 1U : 0U;
        }
    }

    return core::Error::ok();
}

core::Error stage_refine_coastlines(const GenerationParams& params, WorldMap& world) noexcept {
    const int w = world.width;
    const int h = world.height;
    const std::size_t total = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    if (total == 0 || world.land_mask.size() != total) {
        return core::Error::make(core::ErrorCode::InvalidState, "Continent not generated");
    }

    // Step A: Prune tiny unusable islands while always preserving the largest continent.
    std::vector<std::uint8_t> visited(total, 0U);
    std::vector<std::size_t> queue;
    queue.reserve(4096);

    struct CompInfo {
        std::size_t start = 0;
        std::size_t size = 0;
    };
    std::vector<CompInfo> land_comps;

    for (std::size_t idx = 0; idx < total; ++idx) {
        if (world.land_mask[idx] == 0 || visited[idx] != 0) {
            continue;
        }
        queue.clear();
        queue.push_back(idx);
        visited[idx] = 1U;
        std::size_t head = 0;
        while (head < queue.size()) {
            const std::size_t cur = queue[head++];
            const int cx = static_cast<int>(cur % static_cast<std::size_t>(w));
            const int cy = static_cast<int>(cur / static_cast<std::size_t>(w));
            for (int d = 0; d < 4; ++d) {
                const int nx = cx + kDir4X[d];
                const int ny = cy + kDir4Y[d];
                if (nx < 0 || ny < 0 || nx >= w || ny >= h) {
                    continue;
                }
                const std::size_t nidx = cell_index(nx, ny, w);
                if (visited[nidx] == 0 && world.land_mask[nidx] != 0) {
                    visited[nidx] = 1U;
                    queue.push_back(nidx);
                }
            }
        }
        land_comps.push_back(CompInfo{idx, queue.size()});
    }

    if (land_comps.empty()) {
        return core::Error::make(core::ErrorCode::PlatformFailure, "No landmass generated");
    }

    std::size_t main_comp_idx = 0;
    for (std::size_t i = 1; i < land_comps.size(); ++i) {
        if (land_comps[i].size > land_comps[main_comp_idx].size) {
            main_comp_idx = i;
        }
    }

    std::fill(visited.begin(), visited.end(), 0U);
    std::uint16_t next_mass_id = 1;
    std::fill(world.landmass_id.begin(), world.landmass_id.end(), 0U);

    for (std::size_t i = 0; i < land_comps.size(); ++i) {
        const bool keep = (i == main_comp_idx) ||
                          (static_cast<int>(land_comps[i].size) >= params.min_island_pixels);
        const std::uint16_t mass_id = keep ? next_mass_id++ : 0U;

        queue.clear();
        queue.push_back(land_comps[i].start);
        visited[land_comps[i].start] = 1U;
        std::size_t head = 0;
        while (head < queue.size()) {
            const std::size_t cur = queue[head++];
            if (!keep) {
                world.land_mask[cur] = 0U;
                world.landmass_id[cur] = 0U;
            } else {
                world.landmass_id[cur] = mass_id;
            }
            const int cx = static_cast<int>(cur % static_cast<std::size_t>(w));
            const int cy = static_cast<int>(cur / static_cast<std::size_t>(w));
            for (int d = 0; d < 4; ++d) {
                const int nx = cx + kDir4X[d];
                const int ny = cy + kDir4Y[d];
                if (nx < 0 || ny < 0 || nx >= w || ny >= h) {
                    continue;
                }
                const std::size_t nidx = cell_index(nx, ny, w);
                if (visited[nidx] == 0 && world.land_mask[nidx] != 0) {
                    visited[nidx] = 1U;
                    queue.push_back(nidx);
                }
            }
        }
    }

    // Step B: Fill tiny enclosed water puddles inside land (keeps larger inland seas).
    std::fill(visited.begin(), visited.end(), 0U);
    for (std::size_t idx = 0; idx < total; ++idx) {
        if (world.land_mask[idx] != 0 || visited[idx] != 0) {
            continue;
        }
        bool touches_edge = false;
        queue.clear();
        queue.push_back(idx);
        visited[idx] = 1U;
        std::size_t head = 0;
        while (head < queue.size()) {
            const std::size_t cur = queue[head++];
            const int cx = static_cast<int>(cur % static_cast<std::size_t>(w));
            const int cy = static_cast<int>(cur / static_cast<std::size_t>(w));
            if (cx == 0 || cy == 0 || cx == w - 1 || cy == h - 1) {
                touches_edge = true;
            }
            for (int d = 0; d < 4; ++d) {
                const int nx = cx + kDir4X[d];
                const int ny = cy + kDir4Y[d];
                if (nx < 0 || ny < 0 || nx >= w || ny >= h) {
                    continue;
                }
                const std::size_t nidx = cell_index(nx, ny, w);
                if (visited[nidx] == 0 && world.land_mask[nidx] == 0) {
                    visited[nidx] = 1U;
                    queue.push_back(nidx);
                }
            }
        }
        if (!touches_edge && static_cast<int>(queue.size()) < params.min_lake_pixels) {
            for (std::size_t cidx : queue) {
                world.land_mask[cidx] = 1U;
                world.landmass_id[cidx] = 1U;
            }
        }
    }

    // Step C: Multi-source BFS computing shallow water distance bands (up to 16 px).
    std::fill(world.water_distance.begin(), world.water_distance.end(), 255U);
    queue.clear();
    for (std::size_t idx = 0; idx < total; ++idx) {
        if (world.land_mask[idx] != 0) {
            world.water_distance[idx] = 0U;
            queue.push_back(idx);
        }
    }
    std::size_t head = 0;
    while (head < queue.size()) {
        const std::size_t cur = queue[head++];
        const std::uint8_t cur_d = world.water_distance[cur];
        if (cur_d >= 16U) {
            continue;
        }
        const int cx = static_cast<int>(cur % static_cast<std::size_t>(w));
        const int cy = static_cast<int>(cur / static_cast<std::size_t>(w));
        for (int d = 0; d < 4; ++d) {
            const int nx = cx + kDir4X[d];
            const int ny = cy + kDir4Y[d];
            if (nx < 0 || ny < 0 || nx >= w || ny >= h) {
                continue;
            }
            const std::size_t nidx = cell_index(nx, ny, w);
            if (world.water_distance[nidx] > cur_d + 1U) {
                world.water_distance[nidx] = static_cast<std::uint8_t>(cur_d + 1U);
                queue.push_back(nidx);
            }
        }
    }

    return core::Error::ok();
}

core::Error build_border_warp_field(
    const GenerationParams& params,
    const WorldMap& world,
    WarpField& out_warp) noexcept {
    const int w = world.width;
    const int h = world.height;
    const std::size_t total = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);

    out_warp.width = w;
    out_warp.height = h;
    out_warp.dx.assign(total, 0.0f);
    out_warp.dy.assign(total, 0.0f);

    DeterministicRng rng(params.seed ^ 0x517CC1B727220A95ULL);
    const Noise2D noise_x(rng.next_u32());
    const Noise2D noise_y(rng.next_u32());
    const float freq = params.border_warp_frequency;
    const float strength = params.border_warp_strength;

    for (int y = 0; y < h; ++y) {
        const float fy = static_cast<float>(y) * freq;
        for (int x = 0; x < w; ++x) {
            const std::size_t idx = cell_index(x, y, w);
            if (world.land_mask[idx] == 0) {
                continue;
            }
            const float fx = static_cast<float>(x) * freq;
            out_warp.dx[idx] = noise_x.fbm(fx, fy, 2) * strength;
            out_warp.dy[idx] = noise_y.fbm(fx + 11.4f, fy + 6.7f, 2) * strength;
        }
    }

    return core::Error::ok();
}

core::Error stage_place_seeds(
    const GenerationParams& params,
    const WorldMap& world,
    std::vector<ProvinceSeed>& out_seeds) noexcept {
    out_seeds.clear();
    const int w = world.width;
    const int h = world.height;
    const std::size_t total = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);

    std::vector<std::uint32_t> land_indices;
    land_indices.reserve(total / 2);
    for (std::uint32_t idx = 0; idx < static_cast<std::uint32_t>(total); ++idx) {
        if (world.land_mask[idx] != 0) {
            land_indices.push_back(idx);
        }
    }

    if (land_indices.empty()) {
        return core::Error::make(core::ErrorCode::InvalidState, "No land pixels for seed placement");
    }

    const int count = std::max(6, std::min(params.target_provinces, static_cast<int>(land_indices.size())));
    out_seeds.reserve(static_cast<std::size_t>(count));

    // Mitchell's best-candidate sampling: produces well-spaced seeds across irregular shapes.
    DeterministicRng rng(params.seed ^ 0xD1B54A32D192ED03ULL);
    constexpr int kCandidatesPerSeed = 28;

    const std::uint32_t first_idx = land_indices[rng.next_bounded(static_cast<std::uint32_t>(land_indices.size()))];
    out_seeds.push_back(ProvinceSeed{
        static_cast<float>(first_idx % static_cast<std::uint32_t>(w)),
        static_cast<float>(first_idx / static_cast<std::uint32_t>(w)),
        0.0f
    });

    while (static_cast<int>(out_seeds.size()) < count) {
        float best_dist_sq = -1.0f;
        float best_x = out_seeds[0].x;
        float best_y = out_seeds[0].y;

        for (int c = 0; c < kCandidatesPerSeed; ++c) {
            const std::uint32_t cand_idx =
                land_indices[rng.next_bounded(static_cast<std::uint32_t>(land_indices.size()))];
            const float cx = static_cast<float>(cand_idx % static_cast<std::uint32_t>(w));
            const float cy = static_cast<float>(cand_idx / static_cast<std::uint32_t>(w));

            float min_dist_sq = std::numeric_limits<float>::max();
            for (const ProvinceSeed& s : out_seeds) {
                const float dx = cx - s.x;
                const float dy = cy - s.y;
                const float d2 = dx * dx + dy * dy;
                if (d2 < min_dist_sq) {
                    min_dist_sq = d2;
                }
            }

            if (min_dist_sq > best_dist_sq) {
                best_dist_sq = min_dist_sq;
                best_x = cx;
                best_y = cy;
            }
        }

        out_seeds.push_back(ProvinceSeed{best_x, best_y, 0.0f});
    }

    return core::Error::ok();
}

core::Error stage_build_regions(
    const GenerationParams& /*params*/,
    const WarpField& warp,
    const std::vector<ProvinceSeed>& seeds,
    WorldMap& world) noexcept {
    if (seeds.empty()) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Empty seed list");
    }

    const int w = world.width;
    const int h = world.height;
    const std::size_t seed_count = seeds.size();

    for (int y = 0; y < h; ++y) {
        const float fy = static_cast<float>(y);
        for (int x = 0; x < w; ++x) {
            const std::size_t idx = cell_index(x, y, w);
            if (world.land_mask[idx] == 0) {
                world.province_map[idx] = kNoProvince;
                continue;
            }

            const float wx = static_cast<float>(x) + warp.dx[idx];
            const float wy = fy + warp.dy[idx];

            float best_score = std::numeric_limits<float>::max();
            std::uint16_t best_id = 0;

            for (std::size_t s = 0; s < seed_count; ++s) {
                const float dx = wx - seeds[s].x;
                const float dy = wy - seeds[s].y;
                const float score = dx * dx + dy * dy - seeds[s].weight;
                if (score < best_score) {
                    best_score = score;
                    best_id = static_cast<std::uint16_t>(s);
                }
            }

            world.province_map[idx] = best_id;
        }
    }

    return core::Error::ok();
}

core::Error stage_relax_and_repair_regions(
    const GenerationParams& params,
    const WarpField& warp,
    std::vector<ProvinceSeed>& seeds,
    WorldMap& world) noexcept {
    const int w = world.width;
    const int h = world.height;
    const std::size_t seed_count = seeds.size();
    if (seed_count == 0) {
        return core::Error::make(core::ErrorCode::InvalidArgument, "Empty seeds");
    }

    std::vector<double> sum_x(seed_count, 0.0);
    std::vector<double> sum_y(seed_count, 0.0);
    std::vector<std::uint32_t> counts(seed_count, 0U);

    const int iterations = std::max(0, params.lloyd_iterations);
    // Stride-2 subsampling during intermediate Lloyd passes speeds generation ~4x on 1.6 GHz CPUs
    // while keeping full 1-pixel precision on the final border assignment.
    for (int iter = 0; iter < iterations; ++iter) {
        std::fill(sum_x.begin(), sum_x.end(), 0.0);
        std::fill(sum_y.begin(), sum_y.end(), 0.0);
        std::fill(counts.begin(), counts.end(), 0U);

        const int step = (iter + 1 < iterations) ? 2 : 1;
        std::uint64_t total_land = 0;
        for (int y = 0; y < h; y += step) {
            for (int x = 0; x < w; x += step) {
                const std::size_t idx = cell_index(x, y, w);
                if (world.land_mask[idx] == 0) {
                    continue;
                }
                const std::uint16_t pid = world.province_map[idx];
                if (pid == kNoProvince || pid >= seed_count) {
                    continue;
                }
                sum_x[pid] += static_cast<double>(x);
                sum_y[pid] += static_cast<double>(y);
                ++counts[pid];
                ++total_land;
            }
        }

        const float mean_area = (seed_count > 0)
            ? static_cast<float>(total_land) / static_cast<float>(seed_count)
            : 1.0f;
        const float weight_scale = static_cast<float>(step * step);

        for (std::size_t s = 0; s < seed_count; ++s) {
            if (counts[s] == 0) {
                continue;
            }
            const float cx = static_cast<float>(sum_x[s] / static_cast<double>(counts[s]));
            const float cy = static_cast<float>(sum_y[s] / static_cast<double>(counts[s]));
            const int ix = std::max(0, std::min(w - 1, static_cast<int>(cx)));
            const int iy = std::max(0, std::min(h - 1, static_cast<int>(cy)));
            if (world.land_mask[cell_index(ix, iy, w)] != 0) {
                seeds[s].x = seeds[s].x * 0.25f + cx * 0.75f;
                seeds[s].y = seeds[s].y * 0.25f + cy * 0.75f;
            }

            const float area_ratio_err = (static_cast<float>(counts[s]) - mean_area) / mean_area;
            seeds[s].weight -= params.area_balance_strength * area_ratio_err * (mean_area * weight_scale) * 0.55f;
            const float max_w = mean_area * weight_scale * 1.15f;
            seeds[s].weight = clampf(seeds[s].weight, -max_w, max_w);
        }

        const core::Error build_err = stage_build_regions(params, warp, seeds, world);
        if (build_err) {
            return build_err;
        }
    }

    // Eliminate any disconnected province fragments caused by curved borders or bays.
    repair_disconnected_provinces(world);
    return core::Error::ok();
}

core::Error stage_compute_adjacency(const GenerationParams& params, WorldMap& world) noexcept {
    const int w = world.width;
    const int h = world.height;

    std::uint16_t max_pid = 0;
    for (std::uint16_t pid : world.province_map) {
        if (pid != kNoProvince && pid > max_pid) {
            max_pid = pid;
        }
    }

    // Compact province IDs so there are zero empty gaps.
    std::vector<std::uint32_t> raw_counts(static_cast<std::size_t>(max_pid) + 1, 0U);
    for (std::uint16_t pid : world.province_map) {
        if (pid != kNoProvince) {
            ++raw_counts[pid];
        }
    }

    std::vector<std::uint16_t> remap(static_cast<std::size_t>(max_pid) + 1, kNoProvince);
    std::uint16_t compact_count = 0;
    for (std::size_t i = 0; i < raw_counts.size(); ++i) {
        if (raw_counts[i] > 0) {
            remap[i] = compact_count++;
        }
    }

    for (std::uint16_t& pid : world.province_map) {
        if (pid != kNoProvince) {
            pid = remap[pid];
        }
    }

    world.provinces.assign(compact_count, Province{});
    std::vector<double> sum_x(compact_count, 0.0);
    std::vector<double> sum_y(compact_count, 0.0);

    for (std::uint16_t i = 0; i < compact_count; ++i) {
        Province& p = world.provinces[i];
        p.id = i;
        p.min_x = w;
        p.min_y = h;
        p.max_x = -1;
        p.max_y = -1;
    }

    auto add_border = [&](std::uint16_t a, std::uint16_t b) {
        auto& list = world.provinces[a].neighbors;
        for (ProvinceNeighbor& n : list) {
            if (n.province_id == b) {
                ++n.border_length;
                return;
            }
        }
        list.push_back(ProvinceNeighbor{b, 1U});
    };

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::size_t idx = cell_index(x, y, w);
            const std::uint16_t pid = world.province_map[idx];
            if (pid == kNoProvince) {
                continue;
            }

            Province& p = world.provinces[pid];
            ++p.area_pixels;
            sum_x[pid] += static_cast<double>(x);
            sum_y[pid] += static_cast<double>(y);
            p.landmass_id = world.landmass_id[idx];
            p.min_x = std::min(p.min_x, x);
            p.min_y = std::min(p.min_y, y);
            p.max_x = std::max(p.max_x, x);
            p.max_y = std::max(p.max_y, y);

            for (int d = 0; d < 4; ++d) {
                const int nx = x + kDir4X[d];
                const int ny = y + kDir4Y[d];
                if (nx < 0 || ny < 0 || nx >= w || ny >= h) {
                    p.is_coastal = true;
                    continue;
                }
                const std::uint16_t npid = world.province_map[cell_index(nx, ny, w)];
                if (npid == kNoProvince) {
                    p.is_coastal = true;
                } else if (npid != pid) {
                    add_border(pid, npid);
                }
            }
        }
    }

    DeterministicRng rng(params.seed ^ 0x94D049BB133111EBU);
    std::vector<std::string> used_names;
    used_names.reserve(compact_count);

    for (std::uint16_t i = 0; i < compact_count; ++i) {
        Province& p = world.provinces[i];
        if (p.area_pixels > 0) {
            p.center_x = static_cast<float>(sum_x[i] / static_cast<double>(p.area_pixels));
            p.center_y = static_cast<float>(sum_y[i] / static_cast<double>(p.area_pixels));
        }

        // Guarantee unique deterministic province name.
        std::string candidate;
        for (int tries = 0; tries < 24; ++tries) {
            candidate = generate_province_name(rng, static_cast<std::uint16_t>(i + tries));
            if (std::find(used_names.begin(), used_names.end(), candidate) == used_names.end()) {
                break;
            }
        }
        if (std::find(used_names.begin(), used_names.end(), candidate) != used_names.end()) {
            candidate += std::to_string(i + 1);
        }
        used_names.push_back(candidate);
        p.name = candidate;
    }

    // Greedy shade variant assignment (-1, 0, +1) so touching provinces look distinct.
    for (Province& p : world.provinces) {
        int used_mask = 0;
        for (const ProvinceNeighbor& n : p.neighbors) {
            if (n.province_id < p.id) {
                used_mask |= (1 << (world.provinces[n.province_id].shade_variant + 1));
            }
        }
        if ((used_mask & (1 << 1)) == 0) {
            p.shade_variant = 0;
        } else if ((used_mask & (1 << 0)) == 0) {
            p.shade_variant = -1;
        } else if ((used_mask & (1 << 2)) == 0) {
            p.shade_variant = 1;
        } else {
            p.shade_variant = static_cast<std::int8_t>((p.id % 3) - 1);
        }
    }

    return core::Error::ok();
}

core::Error stage_assign_nations(const GenerationParams& /*params*/, WorldMap& world) noexcept {
    if (world.provinces.size() < kNationCount) {
        return core::Error::make(core::ErrorCode::InvalidState, "Too few provinces for 6 nations");
    }

    init_default_nations(world.nations);
    for (Province& p : world.provinces) {
        p.nation_id = kNoNation;
    }

    // Compute continental centroid.
    float cont_cx = 0.0f;
    float cont_cy = 0.0f;
    std::uint64_t total_area = 0;
    for (const Province& p : world.provinces) {
        cont_cx += p.center_x * static_cast<float>(p.area_pixels);
        cont_cy += p.center_y * static_cast<float>(p.area_pixels);
        total_area += p.area_pixels;
    }
    if (total_area > 0) {
        cont_cx /= static_cast<float>(total_area);
        cont_cy /= static_cast<float>(total_area);
    }

    // Step A: Farthest-point sampling selects 6 well-separated anchor provinces.
    std::vector<std::uint16_t> anchors;
    anchors.reserve(kNationCount);

    std::uint16_t first_anchor = 0;
    float best_d2 = -1.0f;
    for (const Province& p : world.provinces) {
        const float dx = p.center_x - cont_cx;
        const float dy = p.center_y - cont_cy;
        const float d2 = dx * dx + dy * dy;
        if (d2 > best_d2) {
            best_d2 = d2;
            first_anchor = p.id;
        }
    }
    anchors.push_back(first_anchor);

    while (anchors.size() < kNationCount) {
        std::uint16_t next_anchor = 0;
        float farthest_min_d2 = -1.0f;
        for (const Province& p : world.provinces) {
            if (std::find(anchors.begin(), anchors.end(), p.id) != anchors.end()) {
                continue;
            }
            float min_d2 = std::numeric_limits<float>::max();
            for (std::uint16_t a : anchors) {
                const float dx = p.center_x - world.provinces[a].center_x;
                const float dy = p.center_y - world.provinces[a].center_y;
                min_d2 = std::min(min_d2, dx * dx + dy * dy);
            }
            if (min_d2 > farthest_min_d2) {
                farthest_min_d2 = min_d2;
                next_anchor = p.id;
            }
        }
        anchors.push_back(next_anchor);
    }

    // Step B: Map anchors geographically to the 6 European-inspired nation names:
    // 0: Albion (west/NW), 1: Varenia (west-central), 2: Dravik (north),
    // 3: Solmark (central), 4: Ostland (east), 5: Meridia (south).
    std::vector<bool> anchor_used(kNationCount, false);
    auto pick_anchor = [&](auto score_fn) -> std::uint16_t {
        std::size_t best_idx = 0;
        float best_score = -std::numeric_limits<float>::max();
        for (std::size_t i = 0; i < anchors.size(); ++i) {
            if (anchor_used[i]) {
                continue;
            }
            const Province& p = world.provinces[anchors[i]];
            const float s = score_fn(p);
            if (s > best_score) {
                best_score = s;
                best_idx = i;
            }
        }
        anchor_used[best_idx] = true;
        return anchors[best_idx];
    };

    const float w_f = static_cast<float>(world.width);
    const float h_f = static_cast<float>(world.height);

    // Albion: northwest / westernmost coastal.
    world.nations[0].anchor_province_id = pick_anchor([&](const Province& p) {
        return (1.0f - p.center_x / w_f) * 1.25f + (1.0f - p.center_y / h_f) * 0.45f + (p.is_coastal ? 0.15f : 0.0f);
    });
    // Ostland: easternmost.
    world.nations[4].anchor_province_id = pick_anchor([&](const Province& p) {
        return (p.center_x / w_f) * 1.35f;
    });
    // Meridia: southernmost.
    world.nations[5].anchor_province_id = pick_anchor([&](const Province& p) {
        return (p.center_y / h_f) * 1.35f;
    });
    // Dravik: northernmost remaining.
    world.nations[2].anchor_province_id = pick_anchor([&](const Province& p) {
        return (1.0f - p.center_y / h_f) * 1.25f;
    });
    // Varenia: westernmost remaining.
    world.nations[1].anchor_province_id = pick_anchor([&](const Province& p) {
        return 1.0f - p.center_x / w_f;
    });
    // Solmark: final remaining anchor.
    world.nations[3].anchor_province_id = pick_anchor([&](const Province&) {
        return 0.0f;
    });

    for (std::uint8_t nid = 0; nid < kNationCount; ++nid) {
        const std::uint16_t aid = world.nations[nid].anchor_province_id;
        world.provinces[aid].nation_id = nid;
    }

    // Step C: Balanced, compactness-driven multi-source region growing over adjacency graph.
    std::uint32_t unassigned = static_cast<std::uint32_t>(world.provinces.size()) - kNationCount;
    std::vector<std::uint32_t> nation_area(kNationCount, 0U);
    std::vector<std::uint32_t> nation_prov_count(kNationCount, 1U);
    for (std::uint8_t nid = 0; nid < kNationCount; ++nid) {
        nation_area[nid] = world.provinces[world.nations[nid].anchor_province_id].area_pixels;
    }

    while (unassigned > 0) {
        // Balance primarily by province count, breaking ties by total area.
        std::uint8_t order[kNationCount] = {0, 1, 2, 3, 4, 5};
        std::sort(order, order + kNationCount, [&](std::uint8_t a, std::uint8_t b) {
            if (nation_prov_count[a] != nation_prov_count[b]) {
                return nation_prov_count[a] < nation_prov_count[b];
            }
            return nation_area[a] < nation_area[b];
        });

        bool expanded_any = false;
        for (std::uint8_t nid : order) {
            const Province& anchor = world.provinces[world.nations[nid].anchor_province_id];
            std::uint16_t best_pid = kNoProvince;
            float best_score = -std::numeric_limits<float>::max();

            for (const Province& p : world.provinces) {
                if (p.nation_id != kNoNation) {
                    continue;
                }
                std::uint32_t shared_border = 0;
                int touched_count = 0;
                for (const ProvinceNeighbor& n : p.neighbors) {
                    if (world.provinces[n.province_id].nation_id == nid) {
                        shared_border += n.border_length;
                        ++touched_count;
                    }
                }
                if (touched_count == 0) {
                    continue;
                }

                const float dx = p.center_x - anchor.center_x;
                const float dy = p.center_y - anchor.center_y;
                const float dist = std::sqrt(dx * dx + dy * dy);
                const float score = static_cast<float>(shared_border) * 0.45f +
                                    static_cast<float>(touched_count) * 18.0f -
                                    dist * 0.35f;
                if (score > best_score) {
                    best_score = score;
                    best_pid = p.id;
                }
            }

            if (best_pid != kNoProvince) {
                world.provinces[best_pid].nation_id = nid;
                nation_area[nid] += world.provinces[best_pid].area_pixels;
                ++nation_prov_count[nid];
                --unassigned;
                expanded_any = true;
                break;
            }
        }

        if (!expanded_any) {
            for (Province& p : world.provinces) {
                if (p.nation_id != kNoNation) {
                    continue;
                }
                std::uint8_t nearest_nid = 0;
                float nearest_d2 = std::numeric_limits<float>::max();
                for (std::uint8_t nid = 0; nid < kNationCount; ++nid) {
                    const Province& a = world.provinces[world.nations[nid].anchor_province_id];
                    const float dx = p.center_x - a.center_x;
                    const float dy = p.center_y - a.center_y;
                    const float d2 = dx * dx + dy * dy;
                    if (d2 < nearest_d2) {
                        nearest_d2 = d2;
                        nearest_nid = nid;
                    }
                }
                p.nation_id = nearest_nid;
                nation_area[nearest_nid] += p.area_pixels;
                ++nation_prov_count[nearest_nid];
                --unassigned;
                break;
            }
        }
    }

    rebuild_nation_summaries(world);
    return core::Error::ok();
}

core::Error stage_refine_national_borders(WorldMap& world) noexcept {
    // Eliminate single-province peninsulas surrounded mostly by one neighbor nation.
    const std::size_t target_per_nation = world.provinces.size() / kNationCount;

    for (int pass = 0; pass < 3; ++pass) {
        bool changed = false;
        for (Province& p : world.provinces) {
            const std::uint8_t own_nid = p.nation_id;
            if (own_nid >= kNationCount || world.nations[own_nid].provinces.size() <= 5) {
                continue;
            }

            std::uint32_t border_by_nation[kNationCount] = {};
            int count_by_nation[kNationCount] = {};
            for (const ProvinceNeighbor& n : p.neighbors) {
                const std::uint8_t nid = world.provinces[n.province_id].nation_id;
                if (nid < kNationCount) {
                    border_by_nation[nid] += n.border_length;
                    ++count_by_nation[nid];
                }
            }

            if (count_by_nation[own_nid] > 1) {
                continue;
            }

            std::uint8_t best_nid = own_nid;
            std::uint32_t best_border = border_by_nation[own_nid];
            for (std::uint8_t nid = 0; nid < kNationCount; ++nid) {
                if (nid == own_nid) {
                    continue;
                }
                if (world.nations[nid].provinces.size() >= target_per_nation + 2) {
                    continue;
                }
                if (count_by_nation[nid] >= 2 && border_by_nation[nid] > best_border * 2U) {
                    best_border = border_by_nation[nid];
                    best_nid = nid;
                }
            }

            if (best_nid != own_nid && is_nation_connected(world, own_nid, p.id)) {
                p.nation_id = best_nid;
                rebuild_nation_summaries(world);
                changed = true;
            }
        }
        if (!changed) {
            break;
        }
    }

    return core::Error::ok();
}

core::Error stage_validate_world(WorldMap& world, std::uint64_t generation_time_us) noexcept {
    WorldValidationReport r = {};
    r.generation_time_us = generation_time_us;
    r.province_count = static_cast<int>(world.provinces.size());
    r.nation_count = static_cast<int>(world.nations.size());

    const std::size_t total_pixels =
        static_cast<std::size_t>(world.width) * static_cast<std::size_t>(world.height);
    std::uint64_t land_pixels = 0;
    std::uint16_t max_mass = 0;

    for (int y = 0; y < world.height; ++y) {
        for (int x = 0; x < world.width; ++x) {
            const std::size_t idx = cell_index(x, y, world.width);
            if (world.land_mask[idx] == 0) {
                continue;
            }
            ++land_pixels;
            if (world.landmass_id[idx] > max_mass) {
                max_mass = world.landmass_id[idx];
            }

            const std::uint16_t pid = world.province_map[idx];
            const std::uint8_t nid = (pid < world.provinces.size()) ? world.provinces[pid].nation_id : kNoNation;
            for (int d = 0; d < 4; ++d) {
                const int nx = x + kDir4X[d];
                const int ny = y + kDir4Y[d];
                if (nx < 0 || ny < 0 || nx >= world.width || ny >= world.height) {
                    ++r.coastline_pixels;
                    continue;
                }
                const std::uint16_t npid = world.province_map[cell_index(nx, ny, world.width)];
                if (npid == kNoProvince) {
                    ++r.coastline_pixels;
                } else if (npid != pid) {
                    const std::uint8_t nnid = world.provinces[npid].nation_id;
                    if (nnid != nid) {
                        ++r.national_border_pixels;
                    } else {
                        ++r.provincial_border_pixels;
                    }
                }
            }
        }
    }

    r.landmass_count = static_cast<int>(max_mass);
    r.land_ratio = (total_pixels > 0)
        ? static_cast<float>(land_pixels) / static_cast<float>(total_pixels)
        : 0.0f;

    r.min_province_area = std::numeric_limits<std::uint32_t>::max();
    double area_sum = 0.0;
    for (const Province& p : world.provinces) {
        if (p.area_pixels == 0) {
            ++r.empty_provinces;
            continue;
        }
        r.min_province_area = std::min(r.min_province_area, p.area_pixels);
        r.max_province_area = std::max(r.max_province_area, p.area_pixels);
        area_sum += static_cast<double>(p.area_pixels);
    }

    if (r.province_count > 0 && r.min_province_area != std::numeric_limits<std::uint32_t>::max()) {
        r.mean_province_area = static_cast<float>(area_sum / static_cast<double>(r.province_count));
        r.area_max_to_min_ratio = static_cast<float>(r.max_province_area) / static_cast<float>(r.min_province_area);

        double sq_diff_sum = 0.0;
        for (const Province& p : world.provinces) {
            const double diff = static_cast<double>(p.area_pixels) - static_cast<double>(r.mean_province_area);
            sq_diff_sum += diff * diff;
        }
        const double stddev = std::sqrt(sq_diff_sum / static_cast<double>(r.province_count));
        r.area_stddev_ratio = (r.mean_province_area > 0.0f)
            ? static_cast<float>(stddev / static_cast<double>(r.mean_province_area))
            : 0.0f;
    } else {
        r.min_province_area = 0;
    }

    r.disconnected_provinces = count_disconnected_provinces(world);

    for (std::uint8_t nid = 0; nid < world.nations.size() && nid < kNationCount; ++nid) {
        r.provinces_per_nation[nid] = static_cast<int>(world.nations[nid].provinces.size());
        if (world.nations[nid].provinces.empty()) {
            ++r.empty_nations;
        } else if (!is_nation_connected(world, nid)) {
            ++r.disconnected_nations;
        }
    }

    r.valid = (r.province_count >= 12) &&
              (r.nation_count == kNationCount) &&
              (r.empty_provinces == 0) &&
              (r.empty_nations == 0) &&
              (r.disconnected_provinces == 0) &&
              (r.disconnected_nations == 0);

    world.report = r;
    return core::Error::ok();
}

core::Error stage_bake_map_buffer(
    const WorldMap& world,
    const MapRenderOptions& options,
    std::vector<std::uint32_t>& out_rgba32) noexcept {
    const int w = world.width;
    const int h = world.height;
    const std::size_t total = static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
    if (total == 0) {
        return core::Error::make(core::ErrorCode::InvalidState, "WorldMap is empty");
    }

    out_rgba32.resize(total);

    // Muted early-20th-century historical atlas palette.
    constexpr graphics::Color kOceanDeep{40, 60, 74, 255};
    constexpr graphics::Color kOceanMid{52, 75, 91, 255};
    constexpr graphics::Color kOceanShallow{68, 96, 112, 255};
    constexpr graphics::Color kOceanCoastFoam{86, 116, 130, 255};
    constexpr graphics::Color kCoastInk{24, 30, 28, 255};
    constexpr graphics::Color kNationalBorderInk{26, 26, 24, 255};
    constexpr graphics::Color kHighlightCream{238, 224, 182, 255};
    constexpr graphics::Color kSelectGold{224, 188, 96, 255};

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const std::size_t idx = cell_index(x, y, w);
            const std::uint16_t pid = world.province_map[idx];

            // ---- Water rendering with shallow coastal shelves ----
            if (pid == kNoProvince || pid >= world.provinces.size()) {
                const std::uint8_t wd = world.water_distance[idx];
                graphics::Color water = kOceanDeep;
                if (wd == 1) {
                    water = kOceanCoastFoam;
                } else if (wd <= 3) {
                    water = kOceanShallow;
                } else if (wd <= 7) {
                    water = kOceanMid;
                } else if (((y & 7) == 0) && (((x + y * 3) & 31) == 0)) {
                    // Subtle cartographic sea hatch speck.
                    water = adjust_color(kOceanDeep, 6);
                }
                out_rgba32[idx] = graphics::pack_rgba32(water);
                continue;
            }

            // ---- Land pixel ----
            const Province& prov = world.provinces[pid];
            const Nation& nation = world.nations[prov.nation_id];

            // Base flat nation color + subtle deterministic province shade variation.
            graphics::Color color = adjust_color(nation.color, static_cast<int>(prov.shade_variant) * 7);

            // Subtle discrete paper-grain relief stipple (keeps flat minimalist pixel feel).
            const float elev = world.elevation[idx];
            if (elev > 0.72f && (((x + y) & 3) == 0)) {
                color = adjust_color(color, 6);
            } else if ((((x * 17 + y * 31) & 63) == 0)) {
                color = adjust_color(color, -4);
            }

            const bool is_selected = (pid == options.selected_province);
            const bool is_hovered = (pid == options.hovered_province);
            if (is_selected) {
                color = mix_color(color, kHighlightCream, 0.30f);
            } else if (is_hovered) {
                color = mix_color(color, kHighlightCream, 0.16f);
            }

            // Check 4-neighbors for coastlines, national borders, and provincial borders.
            bool is_coast = false;
            bool is_nat_border = false;
            bool is_prov_border = false;

            for (int d = 0; d < 4; ++d) {
                const int nx = x + kDir4X[d];
                const int ny = y + kDir4Y[d];
                if (nx < 0 || ny < 0 || nx >= w || ny >= h) {
                    is_coast = true;
                    continue;
                }
                const std::uint16_t npid = world.province_map[cell_index(nx, ny, w)];
                if (npid == kNoProvince || npid >= world.provinces.size()) {
                    is_coast = true;
                } else if (npid != pid) {
                    if (world.provinces[npid].nation_id != prov.nation_id) {
                        is_nat_border = true;
                    } else {
                        is_prov_border = true;
                    }
                }
            }

            // Crisp border layering priority: selection > coast > national border > provincial border.
            if (is_selected && (is_coast || is_nat_border || is_prov_border)) {
                color = kSelectGold;
            } else if (is_hovered && (is_coast || is_nat_border || is_prov_border)) {
                color = mix_color(color, kHighlightCream, 0.55f);
            } else if (is_coast) {
                color = kCoastInk;
            } else if (is_nat_border && options.show_national_borders) {
                color = kNationalBorderInk;
            } else if (is_prov_border && options.show_provincial_borders) {
                // Muted darkened seam between provinces of the same nation.
                if (((x + y) & 1) == 0) {
                    color = adjust_color(color, -26);
                } else {
                    color = adjust_color(color, -14);
                }
            }

            out_rgba32[idx] = graphics::pack_rgba32(color);
        }
    }

    // Subtle pixel center dots at province centroids (purely cartographic reference markers).
    for (const Province& p : world.provinces) {
        const int cx = std::max(1, std::min(w - 2, static_cast<int>(p.center_x + 0.5f)));
        const int cy = std::max(1, std::min(h - 2, static_cast<int>(p.center_y + 0.5f)));
        const bool selected = (p.id == options.selected_province);

        const std::uint32_t ink = graphics::pack_rgba32(kCoastInk);
        const std::uint32_t core = graphics::pack_rgba32(selected ? kSelectGold : kHighlightCream);

        if (selected) {
            for (int dy = -2; dy <= 2; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    const int px = cx + dx;
                    const int py = cy + dy;
                    if (px < 0 || py < 0 || px >= w || py >= h) {
                        continue;
                    }
                    const bool rim = (dx == -2 || dx == 2 || dy == -2 || dy == 2);
                    out_rgba32[cell_index(px, py, w)] = rim ? ink : core;
                }
            }
        } else {
            out_rgba32[cell_index(cx, cy, w)] = core;
            out_rgba32[cell_index(cx - 1, cy, w)] = ink;
            out_rgba32[cell_index(cx + 1, cy, w)] = ink;
            out_rgba32[cell_index(cx, cy - 1, w)] = ink;
            out_rgba32[cell_index(cx, cy + 1, w)] = ink;
        }
    }

    return core::Error::ok();
}

core::Error generate_world(const GenerationParams& params, WorldMap& out_world) noexcept {
    const std::uint64_t t0_ns = platform::get_monotonic_time_ns();

    out_world = WorldMap{};
    core::Error err = stage_generate_continent(params, out_world);
    if (err) return err;

    err = stage_refine_coastlines(params, out_world);
    if (err) return err;

    WarpField warp;
    err = build_border_warp_field(params, out_world, warp);
    if (err) return err;

    std::vector<ProvinceSeed> seeds;
    err = stage_place_seeds(params, out_world, seeds);
    if (err) return err;

    err = stage_build_regions(params, warp, seeds, out_world);
    if (err) return err;

    err = stage_relax_and_repair_regions(params, warp, seeds, out_world);
    if (err) return err;

    err = stage_compute_adjacency(params, out_world);
    if (err) return err;

    err = stage_assign_nations(params, out_world);
    if (err) return err;

    err = stage_refine_national_borders(out_world);
    if (err) return err;

    const std::uint64_t t1_ns = platform::get_monotonic_time_ns();
    const std::uint64_t elapsed_us = (t1_ns >= t0_ns) ? ((t1_ns - t0_ns) / 1000ULL) : 0ULL;

    err = stage_validate_world(out_world, elapsed_us);
    return err;
}

} // namespace engine::world
