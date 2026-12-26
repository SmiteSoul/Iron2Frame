#include <SDL.h>
#include <SDL_version.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "engine/configuration/config.hpp"
#include "engine/core/engine_context.hpp"
#include "engine/core/error.hpp"
#include "engine/core/lifecycle.hpp"
#include "engine/graphics/camera2d.hpp"
#include "engine/graphics/types.hpp"
#include "engine/logging/logger.hpp"
#include "engine/platform/bitmap_font.hpp"
#include "engine/platform/platform_info.hpp"
#include "engine/runtime/app_loop.hpp"
#include "engine/world/rng_noise.hpp"
#include "engine/world/world_generator.hpp"
#include "engine/world/world_types.hpp"

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace {

constexpr int kLogicalWidth = 640;
constexpr int kLogicalHeight = 360;
constexpr int kTopBarHeight = 22;
constexpr int kBottomBarHeight = 34;
constexpr int kMapViewHeight = kLogicalHeight - kTopBarHeight - kBottomBarHeight; // 304 px

constexpr int kMapWidth = 560;
constexpr int kMapHeight = 280;
constexpr int kWindowWidth = 1280;
constexpr int kWindowHeight = 720;
constexpr float kPanSpeedPxPerSec = 170.0f;

constexpr std::uint64_t kCuratedSeeds[] = {1001ULL, 2024ULL, 4217ULL, 7789ULL, 9103ULL};
constexpr int kCuratedSeedCount = static_cast<int>(sizeof(kCuratedSeeds) / sizeof(kCuratedSeeds[0]));

struct HudButton {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    const char* label = "";
};

// Top dev toolbar (y=4..18 inside 640x360 logical canvas).
constexpr HudButton kBtnPrevSeed  {  6, 4, 20, 14, "<"};
constexpr HudButton kBtnNextSeed  { 98, 4, 20, 14, ">"};
constexpr HudButton kBtnRandom    {122, 4, 34, 14, "RAND"};
constexpr HudButton kBtnProvBord  {162, 4, 46, 14, "PROV"};
constexpr HudButton kBtnNatBord   {212, 4, 42, 14, "NAT"};
constexpr HudButton kBtnLabels    {258, 4, 40, 14, "LBL"};
constexpr HudButton kBtnZoomOut   {306, 4, 22, 14, "Z-"};
constexpr HudButton kBtnZoomIn    {332, 4, 22, 14, "Z+"};
constexpr HudButton kBtnReset     {358, 4, 30, 14, "RST"};
constexpr HudButton kBtnScale1x   {394, 4, 22, 14, "1X"};
constexpr HudButton kBtnScale2x   {420, 4, 22, 14, "2X"};

bool point_in_button(int px, int py, const HudButton& btn) noexcept {
    return px >= btn.x && px < (btn.x + btn.w) && py >= btn.y && py < (btn.y + btn.h);
}

void set_color(SDL_Renderer* renderer, engine::graphics::Color c) noexcept {
    SDL_SetRenderDrawColor(renderer, c.r, c.g, c.b, c.a);
}

void draw_bitmap_text(
    SDL_Renderer* renderer,
    int x,
    int y,
    const char* text,
    engine::graphics::Color color,
    int scale = 1) noexcept {
    if (renderer == nullptr || text == nullptr || scale <= 0) {
        return;
    }
    set_color(renderer, color);
    int cx = x;
    int cy = y;
    for (std::size_t i = 0; text[i] != '\0'; ++i) {
        const char ch = text[i];
        if (ch == '\n') {
            cx = x;
            cy += (engine::platform::kBitmapFontHeight + 2) * scale;
            continue;
        }
        const std::uint8_t* glyph = engine::platform::get_glyph_5x7(ch);
        for (int row = 0; row < engine::platform::kBitmapFontHeight; ++row) {
            const std::uint8_t bits = glyph[row];
            for (int col = 0; col < engine::platform::kBitmapFontWidth; ++col) {
                if ((bits & (1U << (4 - col))) != 0) {
                    const SDL_Rect px{cx + col * scale, cy + row * scale, scale, scale};
                    SDL_RenderFillRect(renderer, &px);
                }
            }
        }
        cx += (engine::platform::kBitmapFontWidth + 1) * scale;
    }
}

void draw_button(
    SDL_Renderer* renderer,
    const HudButton& btn,
    bool active,
    engine::graphics::Color bg_idle,
    engine::graphics::Color bg_active,
    engine::graphics::Color border,
    engine::graphics::Color text_color) noexcept {
    const SDL_Rect r{btn.x, btn.y, btn.w, btn.h};
    set_color(renderer, active ? bg_active : bg_idle);
    SDL_RenderFillRect(renderer, &r);
    set_color(renderer, active ? text_color : border);
    SDL_RenderDrawRect(renderer, &r);
    const int text_w = static_cast<int>(std::strlen(btn.label)) * 6 - 1;
    draw_bitmap_text(renderer, btn.x + (btn.w - text_w) / 2, btn.y + 4, btn.label, text_color, 1);
}

struct IronFrontApp {
    engine::core::EngineContext context;
    engine::runtime::ApplicationLoop loop;

    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* map_texture = nullptr;
    const char* renderer_name = "none";
    bool software_renderer = false;

    engine::world::WorldMap world;
    engine::world::MapRenderOptions render_opts;
    std::vector<std::uint32_t> baked_pixels;
    bool map_dirty = true;
    bool show_labels = true;

    engine::graphics::Camera2D camera;
    int display_scale_pref = 0; // 0 = auto (fits window), 1 = 1x (640x360), 2 = 2x (1280x720)
    int curated_index = 0;
    std::uint64_t current_seed = kCuratedSeeds[0];
    engine::world::DeterministicRng seed_rng{0xC0FFEE12345ULL};

    bool quit = false;
    bool pan_left = false;
    bool pan_right = false;
    bool pan_up = false;
    bool pan_down = false;
    bool dragging = false;
    int drag_last_x = 0;
    int drag_last_y = 0;
    int mouse_lx = kLogicalWidth / 2;
    int mouse_ly = kLogicalHeight / 2;
    int window_w = kWindowWidth;
    int window_h = kWindowHeight;

    double fps_accum = 0.0;
    std::uint32_t fps_frames = 0;
    std::uint32_t fps = 0;
};

void reset_camera(IronFrontApp& app) noexcept {
    app.camera.set_viewport(kLogicalWidth, kMapViewHeight);
    app.camera.set_position(static_cast<float>(kMapWidth) * 0.5f, static_cast<float>(kMapHeight) * 0.5f);
    app.camera.set_zoom(1);
}

bool upload_baked_map(IronFrontApp& app) noexcept {
    if (app.renderer == nullptr || app.map_texture == nullptr) {
        return false;
    }
    const engine::core::Error err =
        engine::world::stage_bake_map_buffer(app.world, app.render_opts, app.baked_pixels);
    if (err) {
        ENGINE_LOG_ERROR("world", "Map bake failed: %s", err.message);
        return false;
    }
    const int pitch = app.world.width * 4;
    if (SDL_UpdateTexture(app.map_texture, nullptr, app.baked_pixels.data(), pitch) != 0) {
        ENGINE_LOG_ERROR("gfx", "SDL_UpdateTexture failed: %s", SDL_GetError());
        return false;
    }
    app.map_dirty = false;
    return true;
}

bool regenerate_world(IronFrontApp& app, std::uint64_t seed) noexcept {
    app.current_seed = seed;
    engine::world::GenerationParams params = {};
    params.seed = seed;
    params.width = kMapWidth;
    params.height = kMapHeight;
    params.target_provinces = 40;

    const engine::core::Error err = engine::world::generate_world(params, app.world);
    if (err) {
        ENGINE_LOG_ERROR("world", "World generation failed for seed %llu: %s",
                         static_cast<unsigned long long>(seed), err.message);
        return false;
    }

    app.render_opts.hovered_province = engine::world::kNoProvince;
    app.render_opts.selected_province = engine::world::kNoProvince;
    app.map_dirty = true;
    reset_camera(app);

    const auto& r = app.world.report;
    ENGINE_LOG_INFO(
        "world",
        "Seed %llu | valid=%s | %.1f ms | prov=%d | nat=%d | land=%.1f%% | ratio=%.2fx | disc=%d/%d | A/V/D/S/O/M=%d/%d/%d/%d/%d/%d",
        static_cast<unsigned long long>(seed),
        r.valid ? "YES" : "NO",
        static_cast<double>(r.generation_time_us) / 1000.0,
        r.province_count,
        r.nation_count,
        static_cast<double>(r.land_ratio) * 100.0,
        static_cast<double>(r.area_max_to_min_ratio),
        r.disconnected_provinces,
        r.disconnected_nations,
        r.provinces_per_nation[0],
        r.provinces_per_nation[1],
        r.provinces_per_nation[2],
        r.provinces_per_nation[3],
        r.provinces_per_nation[4],
        r.provinces_per_nation[5]);

    return upload_baked_map(app);
}

void logical_to_map_coords(const IronFrontApp& app, int lx, int ly, int& out_mx, int& out_my) noexcept {
    float wx = 0.0f;
    float wy = 0.0f;
    app.camera.screen_to_world(lx, ly - kTopBarHeight, wx, wy);
    out_mx = static_cast<int>(std::floor(wx));
    out_my = static_cast<int>(std::floor(wy));
}

void apply_display_scale(IronFrontApp& app) noexcept {
    if (app.renderer == nullptr) {
        return;
    }
    if (app.display_scale_pref == 1) {
        // Show crisp 1:1 640x360 centered inside the outer window.
        SDL_RenderSetLogicalSize(app.renderer, 0, 0);
        SDL_RenderSetIntegerScale(app.renderer, SDL_FALSE);
    } else {
        SDL_RenderSetLogicalSize(app.renderer, kLogicalWidth, kLogicalHeight);
        SDL_RenderSetIntegerScale(app.renderer, SDL_TRUE);
    }
}

void poll_events(IronFrontApp& app) noexcept {
    SDL_Event event = {};
    while (SDL_PollEvent(&event) != 0) {
        switch (event.type) {
            case SDL_QUIT:
                app.quit = true;
                break;

            case SDL_WINDOWEVENT:
                if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
                    event.window.event == SDL_WINDOWEVENT_RESIZED) {
                    app.window_w = event.window.data1;
                    app.window_h = event.window.data2;
                }
                break;

            case SDL_KEYDOWN: {
                const SDL_Keycode key = event.key.keysym.sym;
                if (key == SDLK_LEFT || key == SDLK_a) {
                    app.pan_left = true;
                } else if (key == SDLK_RIGHT || key == SDLK_d) {
                    app.pan_right = true;
                } else if (key == SDLK_UP || key == SDLK_w) {
                    app.pan_up = true;
                } else if (key == SDLK_DOWN || key == SDLK_s) {
                    app.pan_down = true;
                } else if (key == SDLK_LEFTBRACKET) {
                    app.curated_index = (app.curated_index + kCuratedSeedCount - 1) % kCuratedSeedCount;
                    regenerate_world(app, kCuratedSeeds[app.curated_index]);
                } else if (key == SDLK_RIGHTBRACKET) {
                    app.curated_index = (app.curated_index + 1) % kCuratedSeedCount;
                    regenerate_world(app, kCuratedSeeds[app.curated_index]);
                } else if (key == SDLK_g) {
                    const std::uint64_t next_seed = 1000ULL + app.seed_rng.next_bounded(9000U);
                    regenerate_world(app, next_seed);
                } else if (key == SDLK_p) {
                    app.render_opts.show_provincial_borders = !app.render_opts.show_provincial_borders;
                    app.map_dirty = true;
                } else if (key == SDLK_n) {
                    app.render_opts.show_national_borders = !app.render_opts.show_national_borders;
                    app.map_dirty = true;
                } else if (key == SDLK_l) {
                    app.show_labels = !app.show_labels;
                } else if (key == SDLK_z) {
                    const int next_z = (app.camera.zoom() >= 4) ? 1 : (app.camera.zoom() + 1);
                    app.camera.set_zoom(next_z);
                } else if (key == SDLK_EQUALS || key == SDLK_PLUS || key == SDLK_KP_PLUS) {
                    app.camera.set_zoom(app.camera.zoom() + 1);
                } else if (key == SDLK_MINUS || key == SDLK_KP_MINUS) {
                    app.camera.set_zoom(app.camera.zoom() - 1);
                } else if (key == SDLK_1) {
                    app.display_scale_pref = 1;
                    apply_display_scale(app);
                } else if (key == SDLK_2) {
                    app.display_scale_pref = 2;
                    apply_display_scale(app);
                } else if (key == SDLK_r || key == SDLK_SPACE) {
                    reset_camera(app);
                } else if (key == SDLK_ESCAPE) {
#if !defined(__EMSCRIPTEN__)
                    app.quit = true;
#else
                    app.render_opts.selected_province = engine::world::kNoProvince;
                    app.map_dirty = true;
#endif
                }
                break;
            }

            case SDL_KEYUP: {
                const SDL_Keycode key = event.key.keysym.sym;
                if (key == SDLK_LEFT || key == SDLK_a) {
                    app.pan_left = false;
                } else if (key == SDLK_RIGHT || key == SDLK_d) {
                    app.pan_right = false;
                } else if (key == SDLK_UP || key == SDLK_w) {
                    app.pan_up = false;
                } else if (key == SDLK_DOWN || key == SDLK_s) {
                    app.pan_down = false;
                }
                break;
            }

            case SDL_MOUSEWHEEL:
                if (event.wheel.y > 0) {
                    app.camera.set_zoom(app.camera.zoom() + 1);
                } else if (event.wheel.y < 0) {
                    app.camera.set_zoom(app.camera.zoom() - 1);
                }
                break;

            case SDL_MOUSEMOTION: {
                int lx = event.motion.x;
                int ly = event.motion.y;
                if (app.display_scale_pref == 1) {
                    lx -= (app.window_w - kLogicalWidth) / 2;
                    ly -= (app.window_h - kLogicalHeight) / 2;
                }
                app.mouse_lx = lx;
                app.mouse_ly = ly;

                if (app.dragging) {
                    const float z = static_cast<float>(app.camera.zoom());
                    const float dx = static_cast<float>(lx - app.drag_last_x) / z;
                    const float dy = static_cast<float>(ly - app.drag_last_y) / z;
                    app.camera.move(-dx, -dy);
                    app.drag_last_x = lx;
                    app.drag_last_y = ly;
                }
                break;
            }

            case SDL_MOUSEBUTTONDOWN: {
                int lx = event.button.x;
                int ly = event.button.y;
                if (app.display_scale_pref == 1) {
                    lx -= (app.window_w - kLogicalWidth) / 2;
                    ly -= (app.window_h - kLogicalHeight) / 2;
                }
                app.mouse_lx = lx;
                app.mouse_ly = ly;

                if (event.button.button == SDL_BUTTON_RIGHT || event.button.button == SDL_BUTTON_MIDDLE) {
                    app.dragging = true;
                    app.drag_last_x = lx;
                    app.drag_last_y = ly;
                } else if (event.button.button == SDL_BUTTON_LEFT) {
                    if (ly < kTopBarHeight) {
                        if (point_in_button(lx, ly, kBtnPrevSeed)) {
                            app.curated_index = (app.curated_index + kCuratedSeedCount - 1) % kCuratedSeedCount;
                            regenerate_world(app, kCuratedSeeds[app.curated_index]);
                        } else if (point_in_button(lx, ly, kBtnNextSeed)) {
                            app.curated_index = (app.curated_index + 1) % kCuratedSeedCount;
                            regenerate_world(app, kCuratedSeeds[app.curated_index]);
                        } else if (point_in_button(lx, ly, kBtnRandom)) {
                            const std::uint64_t next_seed = 1000ULL + app.seed_rng.next_bounded(9000U);
                            regenerate_world(app, next_seed);
                        } else if (point_in_button(lx, ly, kBtnProvBord)) {
                            app.render_opts.show_provincial_borders = !app.render_opts.show_provincial_borders;
                            app.map_dirty = true;
                        } else if (point_in_button(lx, ly, kBtnNatBord)) {
                            app.render_opts.show_national_borders = !app.render_opts.show_national_borders;
                            app.map_dirty = true;
                        } else if (point_in_button(lx, ly, kBtnLabels)) {
                            app.show_labels = !app.show_labels;
                        } else if (point_in_button(lx, ly, kBtnZoomOut)) {
                            app.camera.set_zoom(app.camera.zoom() - 1);
                        } else if (point_in_button(lx, ly, kBtnZoomIn)) {
                            app.camera.set_zoom(app.camera.zoom() + 1);
                        } else if (point_in_button(lx, ly, kBtnReset)) {
                            reset_camera(app);
                        } else if (point_in_button(lx, ly, kBtnScale1x)) {
                            app.display_scale_pref = 1;
                            apply_display_scale(app);
                        } else if (point_in_button(lx, ly, kBtnScale2x)) {
                            app.display_scale_pref = 2;
                            apply_display_scale(app);
                        }
                    } else if (ly < kTopBarHeight + kMapViewHeight) {
                        int mx = 0, my = 0;
                        logical_to_map_coords(app, lx, ly, mx, my);
                        const std::uint16_t pid = app.world.province_at(mx, my);
                        if (pid != app.render_opts.selected_province) {
                            app.render_opts.selected_province = pid;
                            app.map_dirty = true;
                        }
                    }
                }
                break;
            }

            case SDL_MOUSEBUTTONUP:
                if (event.button.button == SDL_BUTTON_RIGHT || event.button.button == SDL_BUTTON_MIDDLE) {
                    app.dragging = false;
                }
                break;

            default:
                break;
        }
    }

    // Update hovered province cleanly when cursor is over the map region.
    std::uint16_t new_hover = engine::world::kNoProvince;
    if (app.mouse_ly >= kTopBarHeight && app.mouse_ly < (kTopBarHeight + kMapViewHeight) &&
        app.mouse_lx >= 0 && app.mouse_lx < kLogicalWidth) {
        int mx = 0, my = 0;
        logical_to_map_coords(app, app.mouse_lx, app.mouse_ly, mx, my);
        new_hover = app.world.province_at(mx, my);
    }
    if (new_hover != app.render_opts.hovered_province) {
        app.render_opts.hovered_province = new_hover;
        app.map_dirty = true;
    }
}

engine::core::Error on_init(void* user_data) noexcept {
    auto* app = static_cast<IronFrontApp*>(user_data);
    if (app == nullptr) {
        return engine::core::Error::make(engine::core::ErrorCode::InvalidArgument, "Null app state");
    }

    // Force NEAREST sampling globally; no offscreen render target is required!
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        return engine::core::Error::make(engine::core::ErrorCode::PlatformFailure, "SDL_Init failed");
    }

    app->window = SDL_CreateWindow(
        "Iron Front - Procedural World Generation (C++17 / SDL2)",
        SDL_WINDOWPOS_CENTERED,
        SDL_WINDOWPOS_CENTERED,
        kWindowWidth,
        kWindowHeight,
        SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
    if (app->window == nullptr) {
        SDL_Quit();
        return engine::core::Error::make(engine::core::ErrorCode::PlatformFailure, "SDL_CreateWindow failed");
    }

    app->renderer = SDL_CreateRenderer(
        app->window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    app->software_renderer = false;
    if (app->renderer == nullptr) {
        app->renderer = SDL_CreateRenderer(app->window, -1, SDL_RENDERER_SOFTWARE);
        app->software_renderer = (app->renderer != nullptr);
    }
    if (app->renderer == nullptr) {
        SDL_DestroyWindow(app->window);
        app->window = nullptr;
        SDL_Quit();
        return engine::core::Error::make(engine::core::ErrorCode::PlatformFailure, "SDL_CreateRenderer failed");
    }

    SDL_RendererInfo info = {};
    if (SDL_GetRendererInfo(app->renderer, &info) == 0 && info.name != nullptr) {
        app->renderer_name = info.name;
    } else {
        app->renderer_name = app->software_renderer ? "software" : "unknown";
    }

    // Direct logical presentation without requiring SDL_TEXTUREACCESS_TARGET (Win7 safe).
    SDL_RenderSetLogicalSize(app->renderer, kLogicalWidth, kLogicalHeight);
    SDL_RenderSetIntegerScale(app->renderer, SDL_TRUE);

    app->map_texture = SDL_CreateTexture(
        app->renderer,
        SDL_PIXELFORMAT_RGBA32,
        SDL_TEXTUREACCESS_STREAMING,
        kMapWidth,
        kMapHeight);
    if (app->map_texture == nullptr) {
        ENGINE_LOG_ERROR("gfx", "Failed to create map texture: %s", SDL_GetError());
        return engine::core::Error::make(engine::core::ErrorCode::PlatformFailure, "SDL_CreateTexture failed");
    }
#if SDL_VERSION_ATLEAST(2, 0, 12)
    SDL_SetTextureScaleMode(app->map_texture, SDL_ScaleModeNearest);
#endif
    SDL_SetTextureBlendMode(app->map_texture, SDL_BLENDMODE_NONE);

    if (!regenerate_world(*app, kCuratedSeeds[0])) {
        return engine::core::Error::make(engine::core::ErrorCode::PlatformFailure, "Initial world generation failed");
    }

    const std::size_t map_vram_bytes = static_cast<std::size_t>(kMapWidth * kMapHeight * 4);
    ENGINE_LOG_INFO(
        "gfx",
        "World preview ready | map=%dx%d | view=%dx%d | renderer=%s | no render-target | est VRAM: %.2f MiB",
        kMapWidth, kMapHeight, kLogicalWidth, kLogicalHeight,
        app->renderer_name,
        static_cast<double>(map_vram_bytes) / (1024.0 * 1024.0));
    return engine::core::Error::ok();
}

bool on_update(double delta_seconds, void* user_data) noexcept {
    auto* app = static_cast<IronFrontApp*>(user_data);
    if (app == nullptr) {
        return false;
    }

    poll_events(*app);
    if (app->quit) {
        return false;
    }

    const float speed = kPanSpeedPxPerSec / static_cast<float>(app->camera.zoom());
    const float dt = static_cast<float>(delta_seconds);
    if (app->pan_left) {
        app->camera.move(-speed * dt, 0.0f);
    }
    if (app->pan_right) {
        app->camera.move(speed * dt, 0.0f);
    }
    if (app->pan_up) {
        app->camera.move(0.0f, -speed * dt);
    }
    if (app->pan_down) {
        app->camera.move(0.0f, speed * dt);
    }
    app->camera.clamp_to_bounds(40.0f, 30.0f, static_cast<float>(kMapWidth) - 40.0f, static_cast<float>(kMapHeight) - 30.0f);

    if (app->map_dirty) {
        upload_baked_map(*app);
    }

    app->fps_accum += delta_seconds;
    ++app->fps_frames;
    if (app->fps_accum >= 0.25) {
        app->fps = static_cast<std::uint32_t>(
            (static_cast<double>(app->fps_frames) / app->fps_accum) + 0.5);
        app->fps_accum = 0.0;
        app->fps_frames = 0;
    }

    using engine::graphics::Color;
    constexpr Color kOuterDark{18, 25, 31, 255};
    constexpr Color kOceanFill{40, 60, 74, 255};
    constexpr Color kBarBg{22, 26, 28, 255};
    constexpr Color kBarBorder{58, 66, 62, 255};
    constexpr Color kBtnIdle{32, 38, 42, 255};
    constexpr Color kBtnActive{74, 92, 68, 255};
    constexpr Color kTextCream{222, 212, 188, 255};
    constexpr Color kTextMuted{152, 162, 154, 255};
    constexpr Color kTextBrass{214, 180, 96, 255};
    constexpr Color kInkShadow{18, 20, 18, 255};

    set_color(app->renderer, kOuterDark);
    SDL_RenderClear(app->renderer);

    const int ox = (app->display_scale_pref == 1) ? ((app->window_w - kLogicalWidth) / 2) : 0;
    const int oy = (app->display_scale_pref == 1) ? ((app->window_h - kLogicalHeight) / 2) : 0;

    // 1. Draw the cached world texture clipped to the map region in ONE single SDL_RenderCopy.
    const SDL_Rect map_clip{ox, oy + kTopBarHeight, kLogicalWidth, kMapViewHeight};
    set_color(app->renderer, kOceanFill);
    SDL_RenderFillRect(app->renderer, &map_clip);
    SDL_RenderSetClipRect(app->renderer, &map_clip);

    int map_sx = 0;
    int map_sy = 0;
    app->camera.world_to_screen(0.0f, 0.0f, map_sx, map_sy);
    const int zoom = app->camera.zoom();
    const SDL_Rect dst{
        ox + map_sx,
        oy + kTopBarHeight + map_sy,
        kMapWidth * zoom,
        kMapHeight * zoom
    };
    SDL_RenderCopy(app->renderer, app->map_texture, nullptr, &dst);

    // Optional crisp cartographic nation labels rendered from C++ over each nation centroid.
    if (app->show_labels) {
        for (const engine::world::Nation& nation : app->world.nations) {
            if (nation.provinces.empty()) {
                continue;
            }
            int lx = 0, ly = 0;
            app->camera.world_to_screen(nation.center_x, nation.center_y, lx, ly);
            const int text_w = static_cast<int>(nation.name.size()) * 6 - 1;
            const int tx = ox + lx - text_w / 2;
            const int ty = oy + kTopBarHeight + ly - 4;
            draw_bitmap_text(app->renderer, tx - 1, ty, nation.name.c_str(), kInkShadow, 1);
            draw_bitmap_text(app->renderer, tx + 1, ty, nation.name.c_str(), kInkShadow, 1);
            draw_bitmap_text(app->renderer, tx, ty - 1, nation.name.c_str(), kInkShadow, 1);
            draw_bitmap_text(app->renderer, tx, ty + 1, nation.name.c_str(), kInkShadow, 1);
            draw_bitmap_text(app->renderer, tx + 1, ty + 1, nation.name.c_str(), kInkShadow, 1);
            draw_bitmap_text(app->renderer, tx, ty, nation.name.c_str(), kTextCream, 1);
        }
    }

    SDL_RenderSetClipRect(app->renderer, nullptr);

    // 2. Top developer control bar.
    const SDL_Rect top_bar{ox, oy, kLogicalWidth, kTopBarHeight};
    set_color(app->renderer, kBarBg);
    SDL_RenderFillRect(app->renderer, &top_bar);
    set_color(app->renderer, kBarBorder);
    SDL_RenderDrawLine(app->renderer, ox, oy + kTopBarHeight - 1, ox + kLogicalWidth, oy + kTopBarHeight - 1);

    char seed_label[32];
    std::snprintf(seed_label, sizeof(seed_label), "SEED:%llu",
                  static_cast<unsigned long long>(app->current_seed));
    draw_bitmap_text(app->renderer, ox + 30, oy + 8, seed_label, kTextBrass, 1);

    auto draw_btn_offset = [&](const HudButton& b, bool active, Color text_c) {
        const HudButton shifted{b.x + ox, b.y + oy, b.w, b.h, b.label};
        draw_button(app->renderer, shifted, active, kBtnIdle, kBtnActive, kBarBorder, text_c);
    };

    draw_btn_offset(kBtnPrevSeed, false, kTextCream);
    draw_btn_offset(kBtnNextSeed, false, kTextCream);
    draw_btn_offset(kBtnRandom, false, kTextBrass);
    draw_btn_offset(kBtnProvBord, app->render_opts.show_provincial_borders, kTextCream);
    draw_btn_offset(kBtnNatBord, app->render_opts.show_national_borders, kTextCream);
    draw_btn_offset(kBtnLabels, app->show_labels, kTextCream);
    draw_btn_offset(kBtnZoomOut, false, kTextBrass);
    draw_btn_offset(kBtnZoomIn, false, kTextBrass);
    draw_btn_offset(kBtnReset, false, kTextMuted);
    draw_btn_offset(kBtnScale1x, app->display_scale_pref == 1, kTextCream);
    draw_btn_offset(kBtnScale2x, app->display_scale_pref != 1, kTextCream);

    char top_right[48];
#if defined(__EMSCRIPTEN__)
    std::snprintf(top_right, sizeof(top_right), "WASM | Z:%dX | FPS:%u", zoom, static_cast<unsigned int>(app->fps));
#else
    std::snprintf(top_right, sizeof(top_right), "NAT | Z:%dX | FPS:%u", zoom, static_cast<unsigned int>(app->fps));
#endif
    draw_bitmap_text(app->renderer, ox + kLogicalWidth - 134, oy + 8, top_right, kTextCream, 1);

    // 3. Bottom province inspector & world validation summary bar.
    const int by = oy + kTopBarHeight + kMapViewHeight;
    const SDL_Rect bot_bar{ox, by, kLogicalWidth, kBottomBarHeight};
    set_color(app->renderer, kBarBg);
    SDL_RenderFillRect(app->renderer, &bot_bar);
    set_color(app->renderer, kBarBorder);
    SDL_RenderDrawLine(app->renderer, ox, by, ox + kLogicalWidth, by);

    const std::uint16_t inspect_pid =
        (app->render_opts.selected_province != engine::world::kNoProvince)
            ? app->render_opts.selected_province
            : app->render_opts.hovered_province;

    char line1[128] = {};
    char line2[128] = {};

    if (inspect_pid != engine::world::kNoProvince && inspect_pid < app->world.provinces.size()) {
        const engine::world::Province& p = app->world.provinces[inspect_pid];
        const engine::world::Nation& n = app->world.nations[p.nation_id];
        std::snprintf(
            line1,
            sizeof(line1),
            "%s #%u %s | %s (%uP) | AREA:%u | NBR:%zu | %s | MASS:%u",
            (inspect_pid == app->render_opts.selected_province) ? "SEL" : "HOV",
            static_cast<unsigned int>(p.id + 1),
            p.name.c_str(),
            n.name.c_str(),
            static_cast<unsigned int>(n.provinces.size()),
            static_cast<unsigned int>(p.area_pixels),
            p.neighbors.size(),
            p.is_coastal ? "COAST" : "INLAND",
            static_cast<unsigned int>(p.landmass_id));
    } else {
        std::snprintf(
            line1,
            sizeof(line1),
            "CLICK PROVINCE TO INSPECT | [ ] SEED | G RAND | P/N BORDERS | WASD PAN | Z ZOOM");
    }

    const auto& r = app->world.report;
    const double vram_mb = static_cast<double>(kMapWidth * kMapHeight * 4) / (1024.0 * 1024.0);
    std::snprintf(
        line2,
        sizeof(line2),
        "PROV:%d NAT:%d LAND:%.1f%% RATIO:%.2fX DISC:%d/%d GEN:%.1fMS VRAM~%.2fMB %s",
        r.province_count,
        r.nation_count,
        static_cast<double>(r.land_ratio) * 100.0,
        static_cast<double>(r.area_max_to_min_ratio),
        r.disconnected_provinces,
        r.disconnected_nations,
        static_cast<double>(r.generation_time_us) / 1000.0,
        vram_mb,
        r.valid ? "OK" : "WARN");

    draw_bitmap_text(app->renderer, ox + 8, by + 6, line1, kTextCream, 1);
    draw_bitmap_text(app->renderer, ox + 8, by + 20, line2, kTextMuted, 1);

    SDL_RenderPresent(app->renderer);
    return true;
}

void on_shutdown(void* user_data) noexcept {
    auto* app = static_cast<IronFrontApp*>(user_data);
    if (app == nullptr) {
        return;
    }
    if (app->map_texture != nullptr) {
        SDL_DestroyTexture(app->map_texture);
        app->map_texture = nullptr;
    }
    if (app->renderer != nullptr) {
        SDL_DestroyRenderer(app->renderer);
        app->renderer = nullptr;
    }
    if (app->window != nullptr) {
        SDL_DestroyWindow(app->window);
        app->window = nullptr;
    }
    SDL_Quit();
}

#if defined(__EMSCRIPTEN__)
void emscripten_tick(void* user_data) {
    auto* app = static_cast<IronFrontApp*>(user_data);
    if (app == nullptr) {
        emscripten_cancel_main_loop();
        return;
    }
    if (!app->loop.run_frame()) {
        app->loop.stop();
        app->context.shutdown();
        emscripten_cancel_main_loop();
    }
}
#endif

} // namespace

int main(int /*argc*/, char** /*argv*/) {
    static IronFrontApp app;

    engine::configuration::AppConfig config = {};
    config.target_fps = 60;
    config.max_frame_dt_ms = 100;
    config.memory_budget_mb = 256;
    config.console_logging = true;
    config.log_level = engine::logging::LogLevel::Info;

    const engine::core::Error init_error = app.context.initialize(config);
    if (init_error) {
        std::fprintf(stderr, "Engine initialization failed: %s (%s)\n",
                     engine::core::to_string(init_error.code),
                     init_error.message);
        return 1;
    }

    engine::runtime::LoopConfig loop_cfg = {};
    loop_cfg.target_fps = config.target_fps;
    loop_cfg.max_frame_dt_ms = config.max_frame_dt_ms;
    loop_cfg.max_frames = 0;
#if defined(__EMSCRIPTEN__)
    loop_cfg.sleep_when_idle = false;
#else
    loop_cfg.sleep_when_idle = true;
#endif

    engine::core::ApplicationHooks hooks = {};
    hooks.on_init = on_init;
    hooks.on_update = on_update;
    hooks.on_shutdown = on_shutdown;
    hooks.user_data = &app;

    const engine::core::Error start_error = app.loop.start(app.context, loop_cfg, hooks);
    if (start_error) {
        ENGINE_LOG_FATAL("runtime", "Failed to start world preview loop: %s (%s)",
                         engine::core::to_string(start_error.code),
                         start_error.message);
        app.context.shutdown();
        return 1;
    }

#if defined(__EMSCRIPTEN__)
    emscripten_set_main_loop_arg(emscripten_tick, &app, 0, 0);
    return 0;
#else
    app.loop.run();
    app.context.shutdown();
    return 0;
#endif
}
