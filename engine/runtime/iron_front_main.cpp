#include <SDL.h>
#include <SDL_version.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "engine/configuration/config.hpp"
#include "engine/core/engine_context.hpp"
#include "engine/core/error.hpp"
#include "engine/core/lifecycle.hpp"
#include "engine/economy/economy_system.hpp"
#include "engine/geo/geo_binary.hpp"
#include "engine/geo/geo_economy_bridge.hpp"
#include "engine/geo/geo_projector.hpp"
#include "engine/geo/geo_types.hpp"
#include "engine/graphics/camera2d.hpp"
#include "engine/graphics/types.hpp"
#include "engine/localization/localization.hpp"
#include "engine/logging/logger.hpp"
#include "engine/military/military_renderer.hpp"
#include "engine/military/military_system.hpp"
#include "engine/ai/ai_manager.hpp"
#include "engine/platform/bitmap_font.hpp"
#include "engine/platform/platform_info.hpp"
#include "engine/runtime/app_loop.hpp"
#include "engine/simulation/simulation_manager.hpp"
#include "engine/world/rng_noise.hpp"
#include "engine/world/world_generator.hpp"
#include "engine/world/world_types.hpp"

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#endif

namespace {

// Resolución lógica interna fija (estética pixel art minimalista).
constexpr int kLogicalWidth = 640;
constexpr int kLogicalHeight = 360;
constexpr int kTopBarHeight = 22;
constexpr int kBottomBarHeight = 34;
constexpr int kMapViewHeight = kLogicalHeight - kTopBarHeight - kBottomBarHeight; // 304 px

constexpr int kMapWidth = 640;
constexpr int kMapHeight = 304;
constexpr int kWindowWidth = 1280;
constexpr int kWindowHeight = 720;
constexpr float kPanSpeedPxPerSec = 170.0f;

constexpr std::uint64_t kCuratedSeeds[] = {8443ULL, 1001ULL, 5507ULL, 9103ULL, 7789ULL};
constexpr int kCuratedSeedCount = static_cast<int>(sizeof(kCuratedSeeds) / sizeof(kCuratedSeeds[0]));

struct HudButton {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    const char* label = "";
};

// Barra superior compartida y botones específicos de modo (y=4..18 dentro de 640x360).
constexpr HudButton kBtnScenario   {  4, 4, 40, 14, "ESCEN"};

// Modo Procedural (x=48..250)
constexpr HudButton kBtnPrevSeed   { 48, 4, 14, 14, "<"};
constexpr HudButton kBtnNextSeed   {122, 4, 14, 14, ">"};
constexpr HudButton kBtnRandom     {139, 4, 32, 14, "AZAR"};
constexpr HudButton kBtnProvBord   {174, 4, 32, 14, "PROV"};
constexpr HudButton kBtnNatBord    {209, 4, 32, 14, "FRON"};

// Modo Mundo Real (x=48..250)
constexpr HudButton kBtnRealYear   { 48, 4, 34, 14, "2026"};
constexpr HudButton kBtnRealLevel  { 85, 4, 34, 14, "LÄND"};
constexpr HudButton kBtnRealBord   {122, 4, 30, 14, "FRON"};
constexpr HudButton kBtnRealCities {155, 4, 30, 14, "CIUD"};
constexpr HudButton kBtnRealRivers {188, 4, 30, 14, "RÍOS"};
constexpr HudButton kBtnRealRes    {221, 4, 26, 14, "REC"};

// Controles comunes (x=254..496)
constexpr HudButton kBtnLabels     {254, 4, 32, 14, "ETIQ"};
constexpr HudButton kBtnZoomOut    {289, 4, 18, 14, "Z-"};
constexpr HudButton kBtnZoomIn     {309, 4, 18, 14, "Z+"};
constexpr HudButton kBtnReset      {329, 4, 24, 14, "RST"};
constexpr HudButton kBtnScale1x    {356, 4, 18, 14, "1X"};
constexpr HudButton kBtnScale2x    {376, 4, 18, 14, "2X"};
constexpr HudButton kBtnEconToggle {395, 4, 24, 14, "ECO"};
constexpr HudButton kBtnInfoToggle {421, 4, 24, 14, "INF"};
constexpr HudButton kBtnSimToggle  {447, 4, 24, 14, "SIM"};
constexpr HudButton kBtnMilToggle  {473, 4, 24, 14, "MIL"};
constexpr HudButton kBtnAIToggle   {499, 4, 20, 14, "IA"};

// Panel selector de Escenarios / Modos (modal centrado, x=90, y=28, w=460, h=276).
constexpr int kScenX = 90;
constexpr int kScenY = 28;
constexpr int kScenW = 460;
constexpr int kScenH = 276;

constexpr HudButton kScenBtnClose     {kScenX + kScenW - 44, kScenY + 4, 38, 12, "CERR"};
constexpr HudButton kScenBtnModeProc  {kScenX + 10,  kScenY + 24, 214, 18, "MODO PROCEDURAL (FICTICIO)"};
constexpr HudButton kScenBtnModeReal  {kScenX + 236, kScenY + 24, 214, 18, "MODO MUNDO REAL (DATOS)"};

// Controles dentro de Modal -> Modo Mundo Real
constexpr HudButton kScenBtnSearchBox {kScenX + 86,  kScenY + 50, 170, 14, ""};
constexpr HudButton kScenBtnSearchClr {kScenX + 260, kScenY + 50, 56,  14, "LIMPIAR"};
constexpr HudButton kScenBtnCountryDE {kScenX + 10,  kScenY + 69, 440, 22, ""};

constexpr HudButton kScenBtnYear2026  {kScenX + 10,  kScenY + 114, 104, 16, "2026 ACTUAL"};
constexpr HudButton kScenBtnYear1989  {kScenX + 122, kScenY + 114, 104, 16, "1989 RFA/RDA"};
constexpr HudButton kScenBtnYear1936  {kScenX + 234, kScenY + 114, 104, 16, "1936 REICH"};
constexpr HudButton kScenBtnYear1914  {kScenX + 346, kScenY + 114, 104, 16, "1914 IMPERIO"};

constexpr HudButton kScenBtnLvl0      {kScenX + 10,  kScenY + 168, 92,  16, "PAÍS"};
constexpr HudButton kScenBtnLvl1      {kScenX + 108, kScenY + 168, 114, 16, "16 ESTADOS"};
constexpr HudButton kScenBtnLvl2      {kScenX + 228, kScenY + 168, 114, 16, "401 DISTRITOS"};
constexpr HudButton kScenBtnLvl3      {kScenX + 348, kScenY + 168, 102, 16, "APROX. *"};

constexpr HudButton kScenBtnGeomToggle{kScenX + 10,  kScenY + 214, 214, 16, "GEOM: SIMPLIFICADA"};
constexpr HudButton kScenBtnOpenSrc   {kScenX + 236, kScenY + 214, 214, 16, "VER FUENTES Y LICENCIAS"};
constexpr HudButton kScenBtnApply     {kScenX + 140, kScenY + 244, 180, 20, "APLICAR ESCENARIO"};

// Controles dentro de Modal -> Modo Procedural
constexpr HudButton kScenBtnSeedPrev  {kScenX + 10,  kScenY + 84,  88,  18, "< SEMILLA"};
constexpr HudButton kScenBtnSeedNext  {kScenX + 104, kScenY + 84,  88,  18, "SEMILLA >"};
constexpr HudButton kScenBtnSeedRand  {kScenX + 198, kScenY + 84,  112, 18, "SEMILLA AL AZAR"};

// Panel técnico de Simulación (lado izquierdo, alternable con SIM / tecla T).
constexpr int kSimPanelX = 6;
constexpr int kSimPanelY = 26;
constexpr int kSimPanelW = 224;
constexpr int kSimPanelH = 128;

constexpr HudButton kSimBtnPlay   {kSimPanelX +   6, kSimPanelY + 34, 38, 14, "INIC"};
constexpr HudButton kSimBtnPause  {kSimPanelX +   6, kSimPanelY + 34, 38, 14, "PAUS"};
constexpr HudButton kSimBtnSpeed  {kSimPanelX +  47, kSimPanelY + 34, 40, 14, "1H/S"};
constexpr HudButton kSimBtnStepH  {kSimPanelX +  90, kSimPanelY + 34, 28, 14, "+1H"};
constexpr HudButton kSimBtnStepD  {kSimPanelX + 121, kSimPanelY + 34, 28, 14, "+1D"};
constexpr HudButton kSimBtnAddEv  {kSimPanelX + 152, kSimPanelY + 34, 28, 14, "+EV"};
constexpr HudButton kSimBtnReset  {kSimPanelX + 183, kSimPanelY + 34, 35, 14, "RST"};

// Panel Inspector Regional / Recursos / Fuentes (lado izquierdo, x=6, y=26, w=274, h=266).
constexpr int kInfoPanelX = 6;
constexpr int kInfoPanelY = 26;
constexpr int kInfoPanelW = 274;
constexpr int kInfoPanelH = 266;

constexpr HudButton kInfoBtnTabReg {kInfoPanelX +   6, kInfoPanelY + 18, 60, 14, "REGIÓN"};
constexpr HudButton kInfoBtnTabRes {kInfoPanelX +  70, kInfoPanelY + 18, 68, 14, "RECURSOS"};
constexpr HudButton kInfoBtnTabSrc {kInfoPanelX + 142, kInfoPanelY + 18, 64, 14, "FUENTES"};
constexpr HudButton kInfoBtnPrevPg {kInfoPanelX + 214, kInfoPanelY + 18, 22, 14, "<"};
constexpr HudButton kInfoBtnNextPg {kInfoPanelX + 240, kInfoPanelY + 18, 22, 14, ">"};

// Panel Militar temporal (lado izquierdo, alternable con MIL / tecla B).
constexpr int kMilPanelX = 6;
constexpr int kMilPanelY = 26;
constexpr int kMilPanelW = 276;
constexpr int kMilPanelH = 272;

constexpr HudButton kMilBtnTabArmy {kMilPanelX +   6, kMilPanelY + 18, 34, 14, "EJÉR"};
constexpr HudButton kMilBtnTabRec  {kMilPanelX +  42, kMilPanelY + 18, 34, 14, "RECL"};
constexpr HudButton kMilBtnTabAnf  {kMilPanelX +  78, kMilPanelY + 18, 30, 14, "ANF"};
constexpr HudButton kMilBtnTabBat  {kMilPanelX + 110, kMilPanelY + 18, 30, 14, "BAT"};
constexpr HudButton kMilBtnTabTerr {kMilPanelX + 142, kMilPanelY + 18, 34, 14, "TERR"};
constexpr HudButton kMilBtnStep1H  {kMilPanelX + 182, kMilPanelY + 18, 26, 14, "+1H"};
constexpr HudButton kMilBtnStep1D  {kMilPanelX + 210, kMilPanelY + 18, 26, 14, "+1D"};
constexpr HudButton kMilBtnStep5D  {kMilPanelX + 238, kMilPanelY + 18, 32, 14, "+5D"};

// Controles tab EJÉR
constexpr HudButton kMilBtnPrevArmy {kMilPanelX +   6, kMilPanelY + 37, 16, 14, "<"};
constexpr HudButton kMilBtnNextArmy {kMilPanelX + 254, kMilPanelY + 37, 16, 14, ">"};
constexpr HudButton kMilBtnMoveMode {kMilPanelX +   6, kMilPanelY + 190, 62, 15, "ORD.MOV"};
constexpr HudButton kMilBtnAtkMode  {kMilPanelX +  72, kMilPanelY + 190, 62, 15, "ATQ.DIS"};
constexpr HudButton kMilBtnCancel   {kMilPanelX + 138, kMilPanelY + 190, 64, 15, "CANC.MOV"};
constexpr HudButton kMilBtnRetreat  {kMilPanelX + 206, kMilPanelY + 190, 64, 15, "RETIRADA"};
constexpr HudButton kMilBtnSplit      {kMilPanelX +   6, kMilPanelY + 210, 62, 15, "DIVID.1"};
constexpr HudButton kMilBtnMerge      {kMilPanelX +  72, kMilPanelY + 210, 64, 15, "FUSION."};
constexpr HudButton kMilBtnForceMarch {kMilPanelX + 140, kMilPanelY + 210, 62, 15, "M.FORZ"};
constexpr HudButton kMilBtnDestroy    {kMilPanelX + 206, kMilPanelY + 210, 64, 15, "DISOLV."};

// Controles tab RECL
constexpr HudButton kMilBtnUnitPrev {kMilPanelX +   6, kMilPanelY + 38, 18, 14, "<"};
constexpr HudButton kMilBtnUnitNext {kMilPanelX + 252, kMilPanelY + 38, 18, 14, ">"};
constexpr HudButton kMilBtnQty1     {kMilPanelX +   6, kMilPanelY + 192, 46, 16, "CANT:1"};
constexpr HudButton kMilBtnQty5     {kMilPanelX +  56, kMilPanelY + 192, 46, 16, "CANT:5"};
constexpr HudButton kMilBtnRecruit  {kMilPanelX + 110, kMilPanelY + 192, 160, 16, "RECLUTAR EN PROV. SEL"};

// Controles tab ANF (transporte y desembarco anfibio)
constexpr HudButton kMilBtnEmbAll   {kMilPanelX +   6, kMilPanelY + 190, 62, 15, "EMB.TOD"};
constexpr HudButton kMilBtnEmbOne   {kMilPanelX +  72, kMilPanelY + 190, 58, 15, "EMB.1"};
constexpr HudButton kMilBtnDisAll   {kMilPanelX + 134, kMilPanelY + 190, 64, 15, "DES.TOD"};
constexpr HudButton kMilBtnDisOne   {kMilPanelX + 202, kMilPanelY + 190, 68, 15, "DES.1"};
constexpr HudButton kMilBtnAnfMove  {kMilPanelX +   6, kMilPanelY + 210, 62, 15, "ORD.NAV"};
constexpr HudButton kMilBtnAnfCanc  {kMilPanelX +  72, kMilPanelY + 210, 64, 15, "CANC.ANF"};
constexpr HudButton kMilBtnAnfFleet {kMilPanelX + 140, kMilPanelY + 210, 64, 15, "SIG.FLOT"};
constexpr HudButton kMilBtnNavGraph {kMilPanelX + 208, kMilPanelY + 210, 62, 15, "G.MAR"};

// Controles tab BAT / TERR paginación e infraestructura anti pay-to-win
constexpr HudButton kMilBtnLogPrev     {kMilPanelX + 220, kMilPanelY + 37, 22, 14, "<"};
constexpr HudButton kMilBtnLogNext     {kMilPanelX + 246, kMilPanelY + 37, 22, 14, ">"};
constexpr HudButton kMilBtnBuildRail   {kMilPanelX +   6, kMilPanelY + 212, 128, 15, "CONST.FERRO"};
constexpr HudButton kMilBtnBuildHarbor {kMilPanelX + 142, kMilPanelY + 212, 128, 15, "CONST.PUERTO"};

// Panel económico y de recursos (lado derecho, alternable con ECON / tecla C).
constexpr int kEconPanelX = 378;
constexpr int kEconPanelY = 26;
constexpr int kEconPanelW = 256;
constexpr int kEconPanelH = 192;

constexpr HudButton kEconBtnPrevNat  {kEconPanelX +   6, kEconPanelY + 19, 16, 14, "<"};
constexpr HudButton kEconBtnNextNat  {kEconPanelX + 114, kEconPanelY + 19, 16, 14, ">"};
constexpr HudButton kEconBtnTabRes   {kEconPanelX + 134, kEconPanelY + 19, 28, 14, "REC"};
constexpr HudButton kEconBtnTabHist  {kEconPanelX + 164, kEconPanelY + 19, 28, 14, "HIS"};
constexpr HudButton kEconBtnTabDiag  {kEconPanelX + 194, kEconPanelY + 19, 28, 14, "DIA"};
constexpr HudButton kEconBtnTabScale {kEconPanelX + 224, kEconPanelY + 19, 26, 14, "ESC"};

constexpr HudButton kEconBtnPlay     {kEconPanelX +   6, kEconPanelY + 37, 42, 14, "INIC"};
constexpr HudButton kEconBtnPause    {kEconPanelX +   6, kEconPanelY + 37, 42, 14, "PAUS"};
constexpr HudButton kEconBtnSpeed    {kEconPanelX +  51, kEconPanelY + 37, 44, 14, "1D/S"};
constexpr HudButton kEconBtnStep1D   {kEconPanelX +  98, kEconPanelY + 37, 36, 14, "+1D"};
constexpr HudButton kEconBtnStep5D   {kEconPanelX + 137, kEconPanelY + 37, 36, 14, "+5D"};
constexpr HudButton kEconBtnStep30D  {kEconPanelX + 176, kEconPanelY + 37, 42, 14, "+30D"};
constexpr HudButton kEconBtnReset    {kEconPanelX + 221, kEconPanelY + 37, 29, 14, "R"};

// Botones de ajuste de escala económica dentro de Tab ESC
constexpr HudButton kScaleOutMinus  {kEconPanelX + 176, kEconPanelY +  72, 20, 13, "-"};
constexpr HudButton kScaleOutPlus   {kEconPanelX + 228, kEconPanelY +  72, 20, 13, "+"};
constexpr HudButton kScalePopMinus  {kEconPanelX + 176, kEconPanelY +  90, 20, 13, "-"};
constexpr HudButton kScalePopPlus   {kEconPanelX + 228, kEconPanelY +  90, 20, 13, "+"};
constexpr HudButton kScaleGdpMinus  {kEconPanelX + 176, kEconPanelY + 108, 20, 13, "-"};
constexpr HudButton kScaleGdpPlus   {kEconPanelX + 228, kEconPanelY + 108, 20, 13, "+"};
constexpr HudButton kScaleMineMinus {kEconPanelX + 176, kEconPanelY + 126, 20, 13, "-"};
constexpr HudButton kScaleMinePlus  {kEconPanelX + 228, kEconPanelY + 126, 20, 13, "+"};
constexpr HudButton kScaleApplyBtn  {kEconPanelX +  12, kEconPanelY + 150, 232, 16, "REAPLICAR CONVERSIÓN ECONÓMICA"};

struct SpeedPreset {
    double world_seconds_per_real_second;
    const char* label;
};

constexpr SpeedPreset kSpeedPresets[] = {
    {60.0,    "1M/S"},
    {600.0,   "10M/S"},
    {3600.0,  "1H/S"},
    {21600.0, "6H/S"},
    {86400.0, "1D/S"},
};
constexpr int kSpeedPresetCount = static_cast<int>(sizeof(kSpeedPresets) / sizeof(kSpeedPresets[0]));

enum class EconTab : int {
    Resources = 0,
    History = 1,
    Diagnostics = 2,
    ConversionScale = 3
};

enum class InfoTab : int {
    Region = 0,
    Resources = 1,
    Sources = 2
};

enum class MilTab : int {
    Armies = 0,
    Recruit = 1,
    Amphibious = 2,
    Battles = 3,
    Terrain = 4
};

enum class MilTargetMode : int {
    None = 0,
    Move = 1,
    RangedAttack = 2
};

enum class AITab : int {
    Summary = 0,
    Decisions = 1,
    Diplomacy = 2,
    Intel = 3,
    Doctrine = 4
};

// Panel de IA, Diplomacia, Inteligencia y Doctrina (alternable con IA / tecla Y).
constexpr int kAIPanelX = 6;
constexpr int kAIPanelY = 26;
constexpr int kAIPanelW = 306;
constexpr int kAIPanelH = 274;

constexpr HudButton kAIBtnTabRes  {kAIPanelX +   6, kAIPanelY + 18, 30, 14, "RES"};
constexpr HudButton kAIBtnTabDec  {kAIPanelX +  38, kAIPanelY + 18, 30, 14, "DEC"};
constexpr HudButton kAIBtnTabDip  {kAIPanelX +  70, kAIPanelY + 18, 30, 14, "DIP"};
constexpr HudButton kAIBtnTabInt  {kAIPanelX + 102, kAIPanelY + 18, 30, 14, "INT"};
constexpr HudButton kAIBtnTabDoc  {kAIPanelX + 134, kAIPanelY + 18, 30, 14, "DOC"};
constexpr HudButton kAIBtnNatPrev {kAIPanelX + 172, kAIPanelY + 18, 16, 14, "<"};
constexpr HudButton kAIBtnNatNext {kAIPanelX + 190, kAIPanelY + 18, 16, 14, ">"};
constexpr HudButton kAIBtnStepD   {kAIPanelX + 209, kAIPanelY + 18, 28, 14, "+1D"};
constexpr HudButton kAIBtnAutoAll {kAIPanelX + 240, kAIPanelY + 18, 32, 14, "AUTO"};
constexpr HudButton kAIBtnClose   {kAIPanelX + 275, kAIPanelY + 18, 25, 14, "CER"};

// Acciones dentro de pestañas DIP / INT / DOC
constexpr HudButton kAIBtnDipWar  {kAIPanelX +   6, kAIPanelY + 236, 56, 14, "GUERRA"};
constexpr HudButton kAIBtnDipPact {kAIPanelX +  66, kAIPanelY + 236, 56, 14, "PACTO"};
constexpr HudButton kAIBtnDipAlly {kAIPanelX + 126, kAIPanelY + 236, 58, 14, "ALIANZA"};
constexpr HudButton kAIBtnDipAcc  {kAIPanelX + 188, kAIPanelY + 236, 54, 14, "ACEPT."};
constexpr HudButton kAIBtnIntRec  {kAIPanelX +   6, kAIPanelY + 236, 62, 14, "RECON."};
constexpr HudButton kAIBtnIntEco  {kAIPanelX +  72, kAIPanelY + 236, 62, 14, "I.ECON"};
constexpr HudButton kAIBtnIntCnt  {kAIPanelX + 138, kAIPanelY + 236, 70, 14, "CONTRA."};
constexpr HudButton kAIBtnIntSab  {kAIPanelX + 212, kAIPanelY + 236, 62, 14, "SABOT."};
constexpr HudButton kAIBtnPgPrev  {kAIPanelX + 248, kAIPanelY + 236, 22, 14, "<"};
constexpr HudButton kAIBtnPgNext  {kAIPanelX + 274, kAIPanelY + 236, 22, 14, ">"};

bool point_in_button(int px, int py, const HudButton& btn) noexcept {
    return px >= btn.x && px < (btn.x + btn.w) && py >= btn.y && py < (btn.y + btn.h);
}

void set_color(SDL_Renderer* renderer, engine::graphics::Color c) noexcept {
    SDL_SetRenderDrawColor(renderer, c.r, c.g, c.b, c.a);
}

/// Dibuja texto UTF-8 con glifos 5x7 incluyendo acentos, diéresis alemanas y Ñ del español.
void draw_bitmap_text(
    SDL_Renderer* renderer,
    int x,
    int y,
    const char* text,
    engine::graphics::Color color,
    int scale = 1,
    int max_width_px = 0) noexcept {
    if (renderer == nullptr || text == nullptr || scale <= 0) {
        return;
    }
    set_color(renderer, color);
    int cx = x;
    int cy = y;
    const int glyph_adv = (engine::platform::kBitmapFontWidth + 1) * scale;
    const char* ptr = text;
    while (*ptr != '\0') {
        const std::uint32_t cp = engine::platform::next_utf8_codepoint(ptr);
        if (cp == '\n') {
            cx = x;
            cy += (engine::platform::kBitmapFontHeight + 2) * scale;
            continue;
        }
        if (max_width_px > 0 && (cx - x + engine::platform::kBitmapFontWidth * scale) > max_width_px) {
            break;
        }
        std::uint32_t base_cp = cp;
        int diacritic = 0; // 1=agudo, 2=virgulilla, 3=diéresis
        switch (cp) {
            case 0x00C1U: case 0x00E1U: base_cp = 'A'; diacritic = 1; break;
            case 0x00C9U: case 0x00E9U: base_cp = 'E'; diacritic = 1; break;
            case 0x00CDU: case 0x00EDU: base_cp = 'I'; diacritic = 1; break;
            case 0x00D3U: case 0x00F3U: base_cp = 'O'; diacritic = 1; break;
            case 0x00DAU: case 0x00FAU: base_cp = 'U'; diacritic = 1; break;
            case 0x00D1U: case 0x00F1U: base_cp = 'N'; diacritic = 2; break;
            case 0x00DCU: case 0x00FCU: base_cp = 'U'; diacritic = 3; break;
            case 0x00C4U: case 0x00E4U: base_cp = 'A'; diacritic = 3; break;
            case 0x00D6U: case 0x00F6U: base_cp = 'O'; diacritic = 3; break;
            default: break;
        }
        const std::uint8_t* glyph = engine::platform::get_glyph_5x7_cp(base_cp);
        for (int row = 0; row < engine::platform::kBitmapFontHeight; ++row) {
            const std::uint8_t bits = glyph[row];
            for (int col = 0; col < engine::platform::kBitmapFontWidth; ++col) {
                if ((bits & (1U << (4 - col))) != 0) {
                    const SDL_Rect px{cx + col * scale, cy + row * scale, scale, scale};
                    SDL_RenderFillRect(renderer, &px);
                }
            }
        }
        if (diacritic == 1) {
            const SDL_Rect d0{cx + 2 * scale, cy - 2 * scale, scale, scale};
            const SDL_Rect d1{cx + 3 * scale, cy - 3 * scale, scale, scale};
            SDL_RenderFillRect(renderer, &d0);
            SDL_RenderFillRect(renderer, &d1);
        } else if (diacritic == 2) {
            const SDL_Rect d0{cx + 1 * scale, cy - 2 * scale, scale, scale};
            const SDL_Rect d1{cx + 2 * scale, cy - 3 * scale, scale, scale};
            const SDL_Rect d2{cx + 3 * scale, cy - 2 * scale, scale, scale};
            SDL_RenderFillRect(renderer, &d0);
            SDL_RenderFillRect(renderer, &d1);
            SDL_RenderFillRect(renderer, &d2);
        } else if (diacritic == 3) {
            const SDL_Rect d0{cx + 1 * scale, cy - 2 * scale, scale, scale};
            const SDL_Rect d1{cx + 3 * scale, cy - 2 * scale, scale, scale};
            SDL_RenderFillRect(renderer, &d0);
            SDL_RenderFillRect(renderer, &d1);
        }
        cx += glyph_adv;
    }
}

void draw_button(
    SDL_Renderer* renderer,
    const HudButton& btn,
    bool active,
    engine::graphics::Color bg_idle,
    engine::graphics::Color bg_active,
    engine::graphics::Color border,
    engine::graphics::Color text_color,
    bool disabled = false) noexcept {
    const SDL_Rect r{btn.x, btn.y, btn.w, btn.h};
    const engine::graphics::Color fg = disabled ? engine::graphics::Color{96, 102, 98, 255} : text_color;
    set_color(renderer, disabled ? engine::graphics::Color{24, 28, 30, 255} : (active ? bg_active : bg_idle));
    SDL_RenderFillRect(renderer, &r);
    set_color(renderer, active ? fg : border);
    SDL_RenderDrawRect(renderer, &r);
    const int text_w = engine::platform::utf8_glyph_count(btn.label) * 6 - 1;
    draw_bitmap_text(
        renderer,
        btn.x + std::max(2, (btn.w - text_w) / 2),
        btn.y + std::max(2, (btn.h - 7) / 2),
        btn.label,
        fg,
        1,
        btn.w - 4);
}

void format_compact_number(double val, char* buf, std::size_t buf_sz) noexcept {
    const double av = std::fabs(val);
    if (av >= 1000000.0) {
        std::snprintf(buf, buf_sz, "%.2fM", val / 1000000.0);
    } else if (av >= 10000.0) {
        std::snprintf(buf, buf_sz, "%.0f", val);
    } else if (av >= 100.0) {
        std::snprintf(buf, buf_sz, "%.0f", val);
    } else {
        std::snprintf(buf, buf_sz, "%.1f", val);
    }
}

void format_stat_line(const char* prefix, const engine::geo::StatField& st, char* out, std::size_t sz) noexcept {
    if (!st.known) {
        std::snprintf(out, sz, "%s: Desconocido", prefix);
        return;
    }
    char num[24];
    format_compact_number(st.value, num, sizeof(num));
    std::snprintf(out, sz, "%s: %s %s (%s)", prefix, num, st.unit.c_str(), st.ref_year.c_str());
}

std::string ascii_lower(const std::string& s) {
    std::string out = s;
    for (char& ch : out) {
        const auto u = static_cast<unsigned char>(ch);
        ch = static_cast<char>(std::tolower(u));
    }
    return out;
}

struct IronFrontApp {
    engine::core::EngineContext context;
    engine::runtime::ApplicationLoop loop;

    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    SDL_Texture* map_texture = nullptr;
    const char* renderer_name = "ninguno";
    bool software_renderer = false;

    // Modo dual independiente: Procedural vs Mundo Real
    engine::geo::WorldGenerationMode mode = engine::geo::WorldGenerationMode::Procedural;
    bool real_pack_loaded = false;
    engine::geo::RealCountryPack real_pack;
    std::int32_t real_year = 2026;
    engine::geo::AdminDetailLevel real_detail = engine::geo::AdminDetailLevel::Admin1;
    engine::geo::RealMapLayerOptions real_layers;
    engine::geo::RealMapContext real_ctx;
    engine::geo::RealToGameEconomyScale econ_scale;

    // Borrador en el selector de escenario antes de aplicar
    engine::geo::WorldGenerationMode draft_mode = engine::geo::WorldGenerationMode::RealWorld;
    std::int32_t draft_year = 2026;
    engine::geo::AdminDetailLevel draft_detail = engine::geo::AdminDetailLevel::Admin1;
    bool draft_use_orig_geom = false;
    std::string country_search;
    bool country_search_focused = false;

    engine::world::WorldMap world;
    engine::world::MapRenderOptions render_opts;
    std::vector<std::uint32_t> baked_pixels;
    bool map_dirty = true;
    bool show_labels = true;

    engine::graphics::Camera2D camera;
    int display_scale_pref = 0;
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

    // Núcleo de simulación (independiente de SDL2), economía y sistema militar.
    engine::simulation::SimulationManager sim;
    engine::economy::EconomySystem econ;
    engine::military::MilitarySystem mil;
    engine::ai::AIManager ai;
    std::vector<engine::simulation::SimulationEvent> upcoming_cache;
    int speed_preset_index = 4; // 1D/S por defecto
    bool show_sim_panel = false;
    bool show_econ_panel = false;
    bool show_info_panel = false;
    bool show_mil_panel = false;
    bool show_ai_panel = false;
    bool show_naval_graph = false;
    bool show_scenario_panel = false;
    EconTab econ_tab = EconTab::Resources;
    InfoTab info_tab = InfoTab::Region;
    MilTab mil_tab = MilTab::Armies;
    AITab ai_tab = AITab::Summary;
    int ai_page = 0;
    std::uint8_t ai_target_nation = 1;
    bool ai_all_auto = false;
    MilTargetMode mil_target_mode = MilTargetMode::None;
    std::uint32_t selected_army_id = engine::military::kInvalidMilitaryId;
    int recruit_unit_index = 0;
    int recruit_qty = 1;
    int mil_log_page = 0;
    int info_page = 0;
    std::uint8_t selected_nation = 0;
    int test_event_counter = 0;
};

const engine::geo::RealScenarioPeriod* active_real_period(const IronFrontApp& app) noexcept {
    if (!app.real_pack_loaded) return nullptr;
    const auto* p = app.real_pack.find_period(app.real_year);
    if (p != nullptr) return p;
    return app.real_pack.periods.empty() ? nullptr : &app.real_pack.periods[0];
}

const engine::geo::RealScenarioPeriod* draft_real_period(const IronFrontApp& app) noexcept {
    if (!app.real_pack_loaded) return nullptr;
    const auto* p = app.real_pack.find_period(app.draft_year);
    if (p != nullptr) return p;
    return app.real_pack.periods.empty() ? nullptr : &app.real_pack.periods[0];
}

const engine::geo::GeoRegion* find_real_region_for_province(
    const engine::geo::RealScenarioPeriod& period,
    const engine::geo::RealMapContext& ctx,
    std::uint16_t pid) noexcept {
    const engine::geo::RealProvinceBinding* b = ctx.find_binding(pid);
    if (b == nullptr) return nullptr;
    for (const auto& r : period.regions) {
        if (r.id == b->source_region_id) {
            return &r;
        }
    }
    return nullptr;
}

bool point_in_sim_panel(const IronFrontApp& app, int lx, int ly) noexcept {
    if (!app.show_sim_panel) return false;
    return lx >= kSimPanelX && lx < (kSimPanelX + kSimPanelW) &&
           ly >= kSimPanelY && ly < (kSimPanelY + kSimPanelH);
}

bool point_in_info_panel(const IronFrontApp& app, int lx, int ly) noexcept {
    if (!app.show_info_panel) return false;
    return lx >= kInfoPanelX && lx < (kInfoPanelX + kInfoPanelW) &&
           ly >= kInfoPanelY && ly < (kInfoPanelY + kInfoPanelH);
}

bool point_in_econ_panel(const IronFrontApp& app, int lx, int ly) noexcept {
    if (!app.show_econ_panel) return false;
    return lx >= kEconPanelX && lx < (kEconPanelX + kEconPanelW) &&
           ly >= kEconPanelY && ly < (kEconPanelY + kEconPanelH);
}

bool point_in_mil_panel(const IronFrontApp& app, int lx, int ly) noexcept {
    if (!app.show_mil_panel) return false;
    return lx >= kMilPanelX && lx < (kMilPanelX + kMilPanelW) &&
           ly >= kMilPanelY && ly < (kMilPanelY + kMilPanelH);
}

bool point_in_ai_panel(const IronFrontApp& app, int lx, int ly) noexcept {
    if (!app.show_ai_panel) return false;
    return lx >= kAIPanelX && lx < (kAIPanelX + kAIPanelW) &&
           ly >= kAIPanelY && ly < (kAIPanelY + kAIPanelH);
}

bool point_in_scenario_panel(const IronFrontApp& app, int lx, int ly) noexcept {
    if (!app.show_scenario_panel) return false;
    return lx >= kScenX && lx < (kScenX + kScenW) &&
           ly >= kScenY && ly < (kScenY + kScenH);
}

void init_simulation_and_economy(IronFrontApp& app) noexcept {
    engine::simulation::SimulationConfig sim_cfg = {};
    if (app.mode == engine::geo::WorldGenerationMode::RealWorld) {
        sim_cfg.start_date = engine::simulation::WorldDate{app.real_year, 1, 1, 0, 0, 0};
    } else {
        sim_cfg.start_date = engine::simulation::WorldDate{1900, 1, 1, 0, 0, 0};
    }
    sim_cfg.rng_seed = 19001918ULL;
    sim_cfg.time_scale = kSpeedPresets[app.speed_preset_index].world_seconds_per_real_second;
    sim_cfg.start_paused = true;
    sim_cfg.enable_calendar_markers = true;
    sim_cfg.initial_event_capacity = 256U;
    app.sim.initialize(sim_cfg);
    app.sim.scheduler().clear();
    app.test_event_counter = 0;

    engine::core::Error econ_err = engine::core::Error::ok();
    if (app.mode == engine::geo::WorldGenerationMode::RealWorld) {
        const engine::geo::RealScenarioPeriod* p = active_real_period(app);
        if (p != nullptr) {
            econ_err = engine::geo::initialize_real_world_economy(
                *p, app.real_ctx, app.world, app.econ_scale, app.sim, app.econ);
        }
    } else {
        engine::economy::EconomyConfig econ_cfg = {};
        econ_err = app.econ.initialize(app.world, app.sim, econ_cfg);
    }
    if (econ_err) {
        ENGINE_LOG_ERROR("econ", "Error al inicializar economía: %s", econ_err.message);
    }

    const engine::geo::RealScenarioPeriod* mp =
        (app.mode == engine::geo::WorldGenerationMode::RealWorld) ? active_real_period(app) : nullptr;
    const engine::geo::RealMapContext* mc =
        (app.mode == engine::geo::WorldGenerationMode::RealWorld) ? &app.real_ctx : nullptr;
    const engine::core::Error mil_err = app.mil.initialize(
        app.world,
        app.sim,
        app.econ,
        engine::military::make_default_military_config(),
        mp,
        mc,
        true);
    if (mil_err) {
        ENGINE_LOG_ERROR("mil", "Error al inicializar sistema militar: %s", mil_err.message);
    }

    engine::ai::AIConfig ai_cfg = {};
    const engine::core::Error ai_err = app.ai.initialize(
        app.world, app.sim, app.econ, app.mil, ai_cfg, app.ai_all_auto ? 0xFFU : 0U);
    if (ai_err) {
        ENGINE_LOG_ERROR("ai", "Error al inicializar IA: %s", ai_err.message);
    } else {
        app.ai.doctrine().load_from_file("data/doctrina_iron_front.json");
    }
    app.ai_page = 0;
    app.ai_target_nation = (app.world.nations.size() > 1U) ? 1U : 0U;

    app.mil_target_mode = MilTargetMode::None;
    app.selected_army_id = engine::military::kInvalidMilitaryId;
    app.mil_log_page = 0;
    for (const auto& a : app.mil.armies()) {
        if (a.is_alive()) {
            app.selected_army_id = a.id;
            app.render_opts.selected_province = a.location_province;
            app.selected_nation = a.owner_nation;
            break;
        }
    }

    if (app.selected_nation >= app.world.nations.size()) {
        app.selected_nation = 0;
    }
}

void schedule_dev_probe_event(IronFrontApp& app) noexcept {
    ++app.test_event_counter;
    const std::int64_t delay_hours = 1 + static_cast<std::int64_t>(app.sim.rng().next_bounded(18U));
    const std::int64_t delay_mins = static_cast<std::int64_t>(app.sim.rng().next_bounded(4U) * 15U);
    char label[24];
    std::snprintf(label, sizeof(label), "SONDA #%d", app.test_event_counter);
    app.sim.schedule_in(
        delay_hours * engine::simulation::kSecondsPerHour + delay_mins * engine::simulation::kSecondsPerMinute,
        engine::simulation::EventType::DiagnosticProbe,
        engine::simulation::kSystemSubsystemId,
        static_cast<std::int32_t>(app.sim.rng().next_bounded(50U)),
        static_cast<std::uint64_t>(app.test_event_counter),
        delay_hours,
        label);
}

void cycle_sim_speed(IronFrontApp& app) noexcept {
    app.speed_preset_index = (app.speed_preset_index + 1) % kSpeedPresetCount;
    app.sim.set_time_scale(kSpeedPresets[app.speed_preset_index].world_seconds_per_real_second);
}

void reset_camera(IronFrontApp& app) noexcept {
    app.camera.set_viewport(kLogicalWidth, kMapViewHeight);
    app.camera.set_zoom(1);
    app.camera.set_position(static_cast<float>(kMapWidth) * 0.5f, static_cast<float>(kMapHeight) * 0.5f);
}

bool upload_baked_map(IronFrontApp& app) noexcept {
    if (app.renderer == nullptr || app.map_texture == nullptr) {
        return false;
    }
    engine::core::Error err = engine::core::Error::ok();
    if (app.mode == engine::geo::WorldGenerationMode::RealWorld) {
        err = engine::geo::bake_real_world_map_buffer(
            app.world,
            app.real_ctx,
            app.real_layers,
            app.render_opts.hovered_province,
            app.render_opts.selected_province,
            app.baked_pixels);
    } else {
        err = engine::world::stage_bake_map_buffer(app.world, app.render_opts, app.baked_pixels);
    }
    if (err) {
        ENGINE_LOG_ERROR("mundo", "Error al hornear el mapa: %s", err.message);
        return false;
    }
    const int pitch = app.world.width * 4;
    if (SDL_UpdateTexture(app.map_texture, nullptr, app.baked_pixels.data(), pitch) != 0) {
        ENGINE_LOG_ERROR("gfx", "Error en SDL_UpdateTexture: %s", SDL_GetError());
        return false;
    }
    app.map_dirty = false;
    return true;
}

bool load_real_scenario(
    IronFrontApp& app,
    std::int32_t year,
    engine::geo::AdminDetailLevel level) noexcept {
    if (!app.real_pack_loaded) {
        ENGINE_LOG_ERROR("geo", "No hay paquete geográfico real cargado");
        return false;
    }
    const engine::geo::RealScenarioPeriod* p = app.real_pack.find_period(year);
    if (p == nullptr) {
        p = &app.real_pack.periods[0];
    }
    if (!p->supports_level(level)) {
        level = p->default_level;
    }

    app.mode = engine::geo::WorldGenerationMode::RealWorld;
    app.real_year = p->year;
    app.real_detail = level;
    app.draft_mode = engine::geo::WorldGenerationMode::RealWorld;
    app.draft_year = p->year;
    app.draft_detail = level;

    const engine::core::Error err = engine::geo::build_real_world_map(
        *p,
        level,
        app.real_layers.use_original_geometry,
        kMapWidth,
        kMapHeight,
        app.world,
        app.real_ctx);
    if (err) {
        ENGINE_LOG_ERROR("geo", "Error al proyectar escenario real: %s", err.message);
        return false;
    }

    app.render_opts.hovered_province = engine::world::kNoProvince;
    app.render_opts.selected_province = engine::world::kNoProvince;
    app.selected_nation = 0;
    app.info_page = 0;
    app.map_dirty = true;
    reset_camera(app);
    init_simulation_and_economy(app);

    ENGINE_LOG_INFO(
        "geo",
        "Modo mundo real activo | escenario=%s | nivel=%s | regiones=%zu | ciudades=%zu | ríos=%zu | recursos=%zu",
        p->title_es.c_str(),
        engine::geo::detail_level_name_es(level),
        app.world.provinces.size(),
        app.real_ctx.cities.size(),
        app.real_ctx.rivers.size(),
        app.real_ctx.resources.size());
    return upload_baked_map(app);
}

bool regenerate_world(IronFrontApp& app, std::uint64_t seed) noexcept {
    app.mode = engine::geo::WorldGenerationMode::Procedural;
    app.draft_mode = engine::geo::WorldGenerationMode::Procedural;
    app.current_seed = seed;
    engine::world::GenerationParams params = {};
    params.seed = seed;
    params.width = kMapWidth;
    params.height = kMapHeight;
    params.target_provinces = 40;

    const engine::core::Error err = engine::world::generate_world(params, app.world);
    if (err) {
        ENGINE_LOG_ERROR("mundo", "Falló la generación para semilla %llu: %s",
                         static_cast<unsigned long long>(seed), err.message);
        return false;
    }

    app.render_opts.hovered_province = engine::world::kNoProvince;
    app.render_opts.selected_province = engine::world::kNoProvince;
    app.selected_nation = 0;
    app.info_page = 0;
    app.map_dirty = true;
    reset_camera(app);
    init_simulation_and_economy(app);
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
    if (app.renderer == nullptr) return;
    if (app.display_scale_pref == 1) {
        SDL_RenderSetLogicalSize(app.renderer, 0, 0);
        SDL_RenderSetIntegerScale(app.renderer, SDL_FALSE);
    } else {
        SDL_RenderSetLogicalSize(app.renderer, kLogicalWidth, kLogicalHeight);
        SDL_RenderSetIntegerScale(app.renderer, SDL_TRUE);
    }
}

void cycle_real_year(IronFrontApp& app) noexcept {
    if (!app.real_pack_loaded || app.real_pack.periods.empty()) return;
    std::size_t idx = 0;
    for (std::size_t i = 0; i < app.real_pack.periods.size(); ++i) {
        if (app.real_pack.periods[i].year == app.real_year) {
            idx = (i + 1U) % app.real_pack.periods.size();
            break;
        }
    }
    const auto& next_p = app.real_pack.periods[idx];
    load_real_scenario(app, next_p.year, next_p.default_level);
}

void cycle_real_level(IronFrontApp& app) noexcept {
    const auto* p = active_real_period(app);
    if (p == nullptr) return;
    for (int step = 1; step <= 4; ++step) {
        const auto cand = static_cast<engine::geo::AdminDetailLevel>(
            (static_cast<int>(app.real_detail) + step) % 4);
        if (p->supports_level(cand)) {
            load_real_scenario(app, app.real_year, cand);
            return;
        }
    }
}

bool country_matches_search(const IronFrontApp& app) noexcept {
    if (!app.real_pack_loaded) return false;
    if (app.country_search.empty()) return true;
    const std::string q = ascii_lower(app.country_search);
    return ascii_lower(app.real_pack.country.name_es).find(q) != std::string::npos ||
           ascii_lower(app.real_pack.country.native_name).find(q) != std::string::npos ||
           ascii_lower(app.real_pack.country.iso3).find(q) != std::string::npos;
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

            case SDL_TEXTINPUT:
                if (app.show_scenario_panel && app.country_search_focused &&
                    app.draft_mode == engine::geo::WorldGenerationMode::RealWorld) {
                    for (const char* p = event.text.text; *p != '\0'; ++p) {
                        const auto uc = static_cast<unsigned char>(*p);
                        if (uc >= 32U && uc < 127U && app.country_search.size() < 20U) {
                            app.country_search.push_back(*p);
                        }
                    }
                }
                break;

            case SDL_KEYDOWN: {
                const SDL_Keycode key = event.key.keysym.sym;
                if (app.show_scenario_panel && app.country_search_focused) {
                    if (key == SDLK_BACKSPACE && !app.country_search.empty()) {
                        app.country_search.pop_back();
                        break;
                    }
                    if (key == SDLK_RETURN || key == SDLK_ESCAPE) {
                        app.country_search_focused = false;
                        if (key == SDLK_ESCAPE) {
                            app.show_scenario_panel = false;
                        }
                        break;
                    }
                    // Permitir teclear letras en buscador de país aunque no dispare SDL_TEXTINPUT en headless
                    if (key >= SDLK_a && key <= SDLK_z && app.country_search.size() < 20U) {
                        app.country_search.push_back(static_cast<char>('A' + (key - SDLK_a)));
                        break;
                    }
                    if (key == SDLK_SPACE && !app.country_search.empty() && app.country_search.size() < 20U) {
                        app.country_search.push_back(' ');
                        break;
                    }
                }

                if (key == SDLK_LEFT || key == SDLK_a) {
                    app.pan_left = true;
                } else if (key == SDLK_RIGHT || key == SDLK_d) {
                    app.pan_right = true;
                } else if (key == SDLK_UP || key == SDLK_w) {
                    app.pan_up = true;
                } else if (key == SDLK_DOWN || key == SDLK_s) {
                    app.pan_down = true;
                } else if (key == SDLK_m) {
                    app.show_scenario_panel = !app.show_scenario_panel;
                    app.country_search_focused = false;
                } else if (key == SDLK_i) {
                    app.show_info_panel = !app.show_info_panel;
                    if (app.show_info_panel) { app.show_sim_panel = false; app.show_mil_panel = false; app.show_ai_panel = false; }
                } else if (key == SDLK_b) {
                    app.show_mil_panel = !app.show_mil_panel;
                    if (app.show_mil_panel) { app.show_info_panel = false; app.show_sim_panel = false; app.show_ai_panel = false; }
                } else if (key == SDLK_y) {
                    app.show_ai_panel = !app.show_ai_panel;
                    if (app.show_ai_panel) { app.show_info_panel = false; app.show_sim_panel = false; app.show_mil_panel = false; }
                } else if (key == SDLK_LEFTBRACKET && app.mode == engine::geo::WorldGenerationMode::Procedural) {
                    app.curated_index = (app.curated_index + kCuratedSeedCount - 1) % kCuratedSeedCount;
                    regenerate_world(app, kCuratedSeeds[app.curated_index]);
                } else if (key == SDLK_RIGHTBRACKET && app.mode == engine::geo::WorldGenerationMode::Procedural) {
                    app.curated_index = (app.curated_index + 1) % kCuratedSeedCount;
                    regenerate_world(app, kCuratedSeeds[app.curated_index]);
                } else if (key == SDLK_g && app.mode == engine::geo::WorldGenerationMode::Procedural) {
                    const std::uint64_t next_seed = 1000ULL + app.seed_rng.next_bounded(9000U);
                    regenerate_world(app, next_seed);
                } else if (key == SDLK_p) {
                    app.render_opts.show_provincial_borders = !app.render_opts.show_provincial_borders;
                    app.real_layers.show_regional_borders = !app.real_layers.show_regional_borders;
                    app.map_dirty = true;
                } else if (key == SDLK_n) {
                    app.render_opts.show_national_borders = !app.render_opts.show_national_borders;
                    app.real_layers.show_country_borders = !app.real_layers.show_country_borders;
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
                } else if (key == SDLK_c) {
                    app.show_econ_panel = !app.show_econ_panel;
                } else if (key == SDLK_t) {
                    app.show_sim_panel = !app.show_sim_panel;
                    if (app.show_sim_panel) { app.show_info_panel = false; app.show_mil_panel = false; app.show_ai_panel = false; }
                } else if (key == SDLK_k) {
                    app.sim.toggle_pause();
                } else if (key == SDLK_f) {
                    cycle_sim_speed(app);
                } else if (key == SDLK_g) {
                    app.show_naval_graph = !app.show_naval_graph;
                } else if (key == SDLK_h) {
                    app.sim.step_one_hour();
                } else if (key == SDLK_j) {
                    app.sim.step_one_day();
                } else if (key == SDLK_u) {
                    app.sim.advance_by_seconds(engine::simulation::kSecondsPerDay * 5);
                } else if (key == SDLK_e) {
                    schedule_dev_probe_event(app);
                } else if (key == SDLK_TAB) {
                    if (!app.world.nations.empty()) {
                        app.selected_nation = static_cast<std::uint8_t>(
                            (static_cast<std::size_t>(app.selected_nation) + 1U) % app.world.nations.size());
                    }
                } else if (key == SDLK_v) {
                    const int max_tabs = (app.mode == engine::geo::WorldGenerationMode::RealWorld) ? 4 : 3;
                    app.econ_tab = static_cast<EconTab>((static_cast<int>(app.econ_tab) + 1) % max_tabs);
                } else if (key == SDLK_ESCAPE) {
                    if (app.mil_target_mode != MilTargetMode::None) {
                        app.mil_target_mode = MilTargetMode::None;
                    } else if (app.show_scenario_panel) {
                        app.show_scenario_panel = false;
                        app.country_search_focused = false;
                    } else {
#if !defined(__EMSCRIPTEN__)
                        app.quit = true;
#else
                        app.render_opts.selected_province = engine::world::kNoProvince;
                        app.map_dirty = true;
#endif
                    }
                }
                break;
            }

            case SDL_KEYUP: {
                const SDL_Keycode key = event.key.keysym.sym;
                if (key == SDLK_LEFT || key == SDLK_a) app.pan_left = false;
                else if (key == SDLK_RIGHT || key == SDLK_d) app.pan_right = false;
                else if (key == SDLK_UP || key == SDLK_w) app.pan_up = false;
                else if (key == SDLK_DOWN || key == SDLK_s) app.pan_down = false;
                break;
            }

            case SDL_MOUSEWHEEL:
                if (!app.show_scenario_panel) {
                    if (event.wheel.y > 0) app.camera.set_zoom(app.camera.zoom() + 1);
                    else if (event.wheel.y < 0) app.camera.set_zoom(app.camera.zoom() - 1);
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
                    break;
                }
                if (event.button.button != SDL_BUTTON_LEFT) {
                    break;
                }

                // 1. Barra superior
                if (ly < kTopBarHeight) {
                    if (point_in_button(lx, ly, kBtnScenario)) {
                        app.show_scenario_panel = !app.show_scenario_panel;
                        app.country_search_focused = false;
                        if (app.show_scenario_panel) {
                            app.draft_mode = app.mode;
                            app.draft_year = app.real_year;
                            app.draft_detail = app.real_detail;
                            app.draft_use_orig_geom = app.real_layers.use_original_geometry;
                        }
                    } else if (app.mode == engine::geo::WorldGenerationMode::RealWorld) {
                        if (point_in_button(lx, ly, kBtnRealYear)) {
                            cycle_real_year(app);
                        } else if (point_in_button(lx, ly, kBtnRealLevel)) {
                            cycle_real_level(app);
                        } else if (point_in_button(lx, ly, kBtnRealBord)) {
                            app.real_layers.show_regional_borders = !app.real_layers.show_regional_borders;
                            app.map_dirty = true;
                        } else if (point_in_button(lx, ly, kBtnRealCities)) {
                            app.real_layers.show_cities = !app.real_layers.show_cities;
                        } else if (point_in_button(lx, ly, kBtnRealRivers)) {
                            app.real_layers.show_rivers = !app.real_layers.show_rivers;
                            app.map_dirty = true;
                        } else if (point_in_button(lx, ly, kBtnRealRes)) {
                            app.real_layers.show_resources = !app.real_layers.show_resources;
                        }
                    } else {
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
                        }
                    }

                    if (point_in_button(lx, ly, kBtnLabels)) {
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
                    } else if (point_in_button(lx, ly, kBtnEconToggle)) {
                        app.show_econ_panel = !app.show_econ_panel;
                        if (app.mode != engine::geo::WorldGenerationMode::RealWorld &&
                            app.econ_tab == EconTab::ConversionScale) {
                            app.econ_tab = EconTab::Resources;
                        }
                    } else if (point_in_button(lx, ly, kBtnInfoToggle)) {
                        app.show_info_panel = !app.show_info_panel;
                        if (app.show_info_panel) { app.show_sim_panel = false; app.show_mil_panel = false; app.show_ai_panel = false; }
                    } else if (point_in_button(lx, ly, kBtnSimToggle)) {
                        app.show_sim_panel = !app.show_sim_panel;
                        if (app.show_sim_panel) { app.show_info_panel = false; app.show_mil_panel = false; app.show_ai_panel = false; }
                    } else if (point_in_button(lx, ly, kBtnMilToggle)) {
                        app.show_mil_panel = !app.show_mil_panel;
                        if (app.show_mil_panel) { app.show_info_panel = false; app.show_sim_panel = false; app.show_ai_panel = false; }
                    } else if (point_in_button(lx, ly, kBtnAIToggle)) {
                        app.show_ai_panel = !app.show_ai_panel;
                        if (app.show_ai_panel) { app.show_info_panel = false; app.show_sim_panel = false; app.show_mil_panel = false; }
                    }
                    break;
                }

                // 2. Modal de selector de escenarios
                if (point_in_scenario_panel(app, lx, ly)) {
                    app.country_search_focused = false;
                    if (point_in_button(lx, ly, kScenBtnClose)) {
                        app.show_scenario_panel = false;
                    } else if (point_in_button(lx, ly, kScenBtnModeProc)) {
                        app.draft_mode = engine::geo::WorldGenerationMode::Procedural;
                    } else if (point_in_button(lx, ly, kScenBtnModeReal)) {
                        app.draft_mode = engine::geo::WorldGenerationMode::RealWorld;
                    } else if (app.draft_mode == engine::geo::WorldGenerationMode::RealWorld) {
                        const auto* dp = draft_real_period(app);
                        if (point_in_button(lx, ly, kScenBtnSearchBox)) {
                            app.country_search_focused = true;
                        } else if (point_in_button(lx, ly, kScenBtnSearchClr)) {
                            app.country_search.clear();
                        } else if (point_in_button(lx, ly, kScenBtnYear2026)) {
                            app.draft_year = 2026;
                            if (const auto* np = draft_real_period(app)) {
                                if (!np->supports_level(app.draft_detail)) app.draft_detail = np->default_level;
                            }
                        } else if (point_in_button(lx, ly, kScenBtnYear1989)) {
                            app.draft_year = 1989;
                            if (const auto* np = draft_real_period(app)) {
                                if (!np->supports_level(app.draft_detail)) app.draft_detail = np->default_level;
                            }
                        } else if (point_in_button(lx, ly, kScenBtnYear1936)) {
                            app.draft_year = 1936;
                            if (const auto* np = draft_real_period(app)) {
                                if (!np->supports_level(app.draft_detail)) app.draft_detail = np->default_level;
                            }
                        } else if (point_in_button(lx, ly, kScenBtnYear1914)) {
                            app.draft_year = 1914;
                            if (const auto* np = draft_real_period(app)) {
                                if (!np->supports_level(app.draft_detail)) app.draft_detail = np->default_level;
                            }
                        } else if (dp != nullptr && point_in_button(lx, ly, kScenBtnLvl0) &&
                                   dp->supports_level(engine::geo::AdminDetailLevel::Country)) {
                            app.draft_detail = engine::geo::AdminDetailLevel::Country;
                        } else if (dp != nullptr && point_in_button(lx, ly, kScenBtnLvl1) &&
                                   dp->supports_level(engine::geo::AdminDetailLevel::Admin1)) {
                            app.draft_detail = engine::geo::AdminDetailLevel::Admin1;
                        } else if (dp != nullptr && point_in_button(lx, ly, kScenBtnLvl2) &&
                                   dp->supports_level(engine::geo::AdminDetailLevel::Admin2)) {
                            app.draft_detail = engine::geo::AdminDetailLevel::Admin2;
                        } else if (dp != nullptr && point_in_button(lx, ly, kScenBtnLvl3) &&
                                   dp->supports_level(engine::geo::AdminDetailLevel::SubdividedApprox)) {
                            app.draft_detail = engine::geo::AdminDetailLevel::SubdividedApprox;
                        } else if (point_in_button(lx, ly, kScenBtnGeomToggle)) {
                            app.draft_use_orig_geom = !app.draft_use_orig_geom;
                        } else if (point_in_button(lx, ly, kScenBtnOpenSrc)) {
                            app.show_scenario_panel = false;
                            app.show_info_panel = true;
                            app.show_sim_panel = false;
                            app.info_tab = InfoTab::Sources;
                            app.info_page = 0;
                        } else if (point_in_button(lx, ly, kScenBtnApply)) {
                            app.real_layers.use_original_geometry = app.draft_use_orig_geom;
                            if (load_real_scenario(app, app.draft_year, app.draft_detail)) {
                                app.show_scenario_panel = false;
                            }
                        }
                    } else {
                        if (point_in_button(lx, ly, kScenBtnSeedPrev)) {
                            app.curated_index = (app.curated_index + kCuratedSeedCount - 1) % kCuratedSeedCount;
                            app.current_seed = kCuratedSeeds[app.curated_index];
                        } else if (point_in_button(lx, ly, kScenBtnSeedNext)) {
                            app.curated_index = (app.curated_index + 1) % kCuratedSeedCount;
                            app.current_seed = kCuratedSeeds[app.curated_index];
                        } else if (point_in_button(lx, ly, kScenBtnSeedRand)) {
                            app.current_seed = 1000ULL + app.seed_rng.next_bounded(9000U);
                        } else if (point_in_button(lx, ly, kScenBtnApply)) {
                            regenerate_world(app, app.current_seed);
                            app.show_scenario_panel = false;
                        }
                    }
                    break;
                }

                // 3. Panel económico
                if (point_in_econ_panel(app, lx, ly)) {
                    if (point_in_button(lx, ly, kEconBtnPrevNat) && !app.world.nations.empty()) {
                        const std::size_t n = app.world.nations.size();
                        app.selected_nation = static_cast<std::uint8_t>((app.selected_nation + n - 1U) % n);
                    } else if (point_in_button(lx, ly, kEconBtnNextNat) && !app.world.nations.empty()) {
                        app.selected_nation = static_cast<std::uint8_t>(
                            (static_cast<std::size_t>(app.selected_nation) + 1U) % app.world.nations.size());
                    } else if (point_in_button(lx, ly, kEconBtnTabRes)) {
                        app.econ_tab = EconTab::Resources;
                    } else if (point_in_button(lx, ly, kEconBtnTabHist)) {
                        app.econ_tab = EconTab::History;
                    } else if (point_in_button(lx, ly, kEconBtnTabDiag)) {
                        app.econ_tab = EconTab::Diagnostics;
                    } else if (app.mode == engine::geo::WorldGenerationMode::RealWorld &&
                               point_in_button(lx, ly, kEconBtnTabScale)) {
                        app.econ_tab = EconTab::ConversionScale;
                    } else if (point_in_button(lx, ly, kEconBtnPlay)) {
                        app.sim.toggle_pause();
                    } else if (point_in_button(lx, ly, kEconBtnSpeed)) {
                        cycle_sim_speed(app);
                    } else if (point_in_button(lx, ly, kEconBtnStep1D)) {
                        app.sim.step_one_day();
                    } else if (point_in_button(lx, ly, kEconBtnStep5D)) {
                        app.sim.advance_by_seconds(engine::simulation::kSecondsPerDay * 5);
                    } else if (point_in_button(lx, ly, kEconBtnStep30D)) {
                        app.sim.advance_by_seconds(engine::simulation::kSecondsPerDay * 30);
                    } else if (point_in_button(lx, ly, kEconBtnReset)) {
                        init_simulation_and_economy(app);
                    } else if (app.econ_tab == EconTab::ConversionScale &&
                               app.mode == engine::geo::WorldGenerationMode::RealWorld) {
                        if (point_in_button(lx, ly, kScaleOutMinus)) {
                            app.econ_scale.global_output_scale_pct = std::max<std::int32_t>(25, app.econ_scale.global_output_scale_pct - 25);
                        } else if (point_in_button(lx, ly, kScaleOutPlus)) {
                            app.econ_scale.global_output_scale_pct = std::min<std::int32_t>(300, app.econ_scale.global_output_scale_pct + 25);
                        } else if (point_in_button(lx, ly, kScalePopMinus)) {
                            app.econ_scale.pop_per_food_consumption = std::max<std::int64_t>(300000, app.econ_scale.pop_per_food_consumption - 200000);
                        } else if (point_in_button(lx, ly, kScalePopPlus)) {
                            app.econ_scale.pop_per_food_consumption = std::min<std::int64_t>(4000000, app.econ_scale.pop_per_food_consumption + 200000);
                        } else if (point_in_button(lx, ly, kScaleGdpMinus)) {
                            app.econ_scale.gdp_mio_per_tax_unit = std::max<std::int64_t>(2000, app.econ_scale.gdp_mio_per_tax_unit - 1000);
                        } else if (point_in_button(lx, ly, kScaleGdpPlus)) {
                            app.econ_scale.gdp_mio_per_tax_unit = std::min<std::int64_t>(30000, app.econ_scale.gdp_mio_per_tax_unit + 1000);
                        } else if (point_in_button(lx, ly, kScaleMineMinus)) {
                            app.econ_scale.active_deposit_bonus_pct = std::max<std::int32_t>(0, app.econ_scale.active_deposit_bonus_pct - 10);
                        } else if (point_in_button(lx, ly, kScaleMinePlus)) {
                            app.econ_scale.active_deposit_bonus_pct = std::min<std::int32_t>(150, app.econ_scale.active_deposit_bonus_pct + 10);
                        } else if (point_in_button(lx, ly, kScaleApplyBtn)) {
                            init_simulation_and_economy(app);
                        }
                    }
                    break;
                }

                // 4. Panel Inspector / Fuentes
                if (point_in_info_panel(app, lx, ly)) {
                    if (point_in_button(lx, ly, kInfoBtnTabReg)) {
                        app.info_tab = InfoTab::Region;
                        app.info_page = 0;
                    } else if (point_in_button(lx, ly, kInfoBtnTabRes)) {
                        app.info_tab = InfoTab::Resources;
                        app.info_page = 0;
                    } else if (point_in_button(lx, ly, kInfoBtnTabSrc)) {
                        app.info_tab = InfoTab::Sources;
                        app.info_page = 0;
                    } else if (point_in_button(lx, ly, kInfoBtnPrevPg)) {
                        app.info_page = std::max(0, app.info_page - 1);
                    } else if (point_in_button(lx, ly, kInfoBtnNextPg)) {
                        ++app.info_page;
                    }
                    break;
                }

                // 5. Panel militar
                if (point_in_mil_panel(app, lx, ly)) {
                    auto cycle_alive_army = [&](int dir) {
                        std::vector<std::uint32_t> alive;
                        for (const auto& a : app.mil.armies()) {
                            if (a.is_alive()) alive.push_back(a.id);
                        }
                        if (alive.empty()) {
                            app.selected_army_id = engine::military::kInvalidMilitaryId;
                            return;
                        }
                        std::size_t idx = 0;
                        for (std::size_t i = 0; i < alive.size(); ++i) {
                            if (alive[i] == app.selected_army_id) { idx = i; break; }
                        }
                        idx = (idx + alive.size() + static_cast<std::size_t>(dir > 0 ? 1 : -1)) % alive.size();
                        app.selected_army_id = alive[idx];
                        if (const auto* sa = app.mil.find_army(app.selected_army_id)) {
                            app.render_opts.selected_province = sa->location_province;
                            app.selected_nation = sa->owner_nation;
                            app.map_dirty = true;
                        }
                    };

                    if (point_in_button(lx, ly, kMilBtnTabArmy)) {
                        app.mil_tab = MilTab::Armies;
                    } else if (point_in_button(lx, ly, kMilBtnTabRec)) {
                        app.mil_tab = MilTab::Recruit;
                        app.mil_target_mode = MilTargetMode::None;
                    } else if (point_in_button(lx, ly, kMilBtnTabAnf)) {
                        app.mil_tab = MilTab::Amphibious;
                        app.mil_target_mode = MilTargetMode::None;
                    } else if (point_in_button(lx, ly, kMilBtnTabBat)) {
                        app.mil_tab = MilTab::Battles;
                        app.mil_log_page = 0;
                        app.mil_target_mode = MilTargetMode::None;
                    } else if (point_in_button(lx, ly, kMilBtnTabTerr)) {
                        app.mil_tab = MilTab::Terrain;
                        app.mil_log_page = 0;
                        app.mil_target_mode = MilTargetMode::None;
                    } else if (point_in_button(lx, ly, kMilBtnStep1H)) {
                        app.sim.step_one_hour();
                    } else if (point_in_button(lx, ly, kMilBtnStep1D)) {
                        app.sim.step_one_day();
                    } else if (point_in_button(lx, ly, kMilBtnStep5D)) {
                        app.sim.advance_by_seconds(engine::simulation::kSecondsPerDay * 5);
                    } else if (app.mil_tab == MilTab::Armies) {
                        if (point_in_button(lx, ly, kMilBtnPrevArmy)) {
                            cycle_alive_army(-1);
                        } else if (point_in_button(lx, ly, kMilBtnNextArmy)) {
                            cycle_alive_army(1);
                        } else if (point_in_button(lx, ly, kMilBtnMoveMode)) {
                            app.mil_target_mode = (app.mil_target_mode == MilTargetMode::Move)
                                                      ? MilTargetMode::None
                                                      : MilTargetMode::Move;
                        } else if (point_in_button(lx, ly, kMilBtnAtkMode)) {
                            app.mil_target_mode = (app.mil_target_mode == MilTargetMode::RangedAttack)
                                                      ? MilTargetMode::None
                                                      : MilTargetMode::RangedAttack;
                        } else if (point_in_button(lx, ly, kMilBtnCancel)) {
                            app.mil.cancel_move_order(app.selected_army_id);
                            app.mil_target_mode = MilTargetMode::None;
                        } else if (point_in_button(lx, ly, kMilBtnRetreat)) {
                            app.mil.order_retreat(app.selected_army_id);
                            app.mil_target_mode = MilTargetMode::None;
                        } else if (point_in_button(lx, ly, kMilBtnSplit)) {
                            if (const auto* sa = app.mil.find_army(app.selected_army_id)) {
                                if (!sa->units.empty()) {
                                    std::uint32_t new_id = engine::military::kInvalidMilitaryId;
                                    if (app.mil.split_army(sa->id, sa->units[0].type, 1, new_id).is_ok()) {
                                        app.selected_army_id = new_id;
                                    }
                                }
                            }
                        } else if (point_in_button(lx, ly, kMilBtnMerge)) {
                            if (const auto* sa = app.mil.find_army(app.selected_army_id)) {
                                const auto same = app.mil.armies_in_province(sa->location_province);
                                for (std::uint32_t oid : same) {
                                    if (oid == sa->id) continue;
                                    if (app.mil.merge_armies(sa->id, oid).is_ok()) break;
                                }
                            }
                        } else if (point_in_button(lx, ly, kMilBtnForceMarch)) {
                            if (const auto* sa = app.mil.find_army(app.selected_army_id)) {
                                app.mil.set_forced_march(sa->id, !sa->forced_march);
                            }
                        } else if (point_in_button(lx, ly, kMilBtnDestroy)) {
                            app.mil.destroy_army(app.selected_army_id);
                            cycle_alive_army(1);
                        }
                    } else if (app.mil_tab == MilTab::Recruit) {
                        if (point_in_button(lx, ly, kMilBtnUnitPrev)) {
                            app.recruit_unit_index = (app.recruit_unit_index + static_cast<int>(engine::military::kUnitTypeCount) - 1) %
                                                     static_cast<int>(engine::military::kUnitTypeCount);
                        } else if (point_in_button(lx, ly, kMilBtnUnitNext)) {
                            app.recruit_unit_index = (app.recruit_unit_index + 1) %
                                                     static_cast<int>(engine::military::kUnitTypeCount);
                        } else if (point_in_button(lx, ly, kMilBtnQty1)) {
                            app.recruit_qty = 1;
                        } else if (point_in_button(lx, ly, kMilBtnQty5)) {
                            app.recruit_qty = 5;
                        } else if (point_in_button(lx, ly, kMilBtnRecruit)) {
                            const std::uint16_t pid = app.render_opts.selected_province;
                            if (pid < app.world.provinces.size()) {
                                const std::uint8_t owner = app.world.provinces[pid].nation_id;
                                app.mil.order_unit_production(
                                    owner, pid,
                                    static_cast<engine::military::UnitType>(app.recruit_unit_index),
                                    app.recruit_qty);
                            }
                        }
                    } else if (app.mil_tab == MilTab::Amphibious) {
                        auto cycle_transport_fleet = [&]() {
                            std::vector<std::uint32_t> fleets;
                            for (const auto& a : app.mil.armies()) {
                                if (a.is_alive() && a.domain == engine::military::UnitDomain::Naval &&
                                    a.transport_capacity_total(app.mil.config()) > 0) {
                                    fleets.push_back(a.id);
                                }
                            }
                            if (fleets.empty()) return;
                            std::size_t idx = 0;
                            for (std::size_t i = 0; i < fleets.size(); ++i) {
                                if (fleets[i] == app.selected_army_id) { idx = i; break; }
                            }
                            idx = (idx + 1U) % fleets.size();
                            app.selected_army_id = fleets[idx];
                            if (const auto* fa = app.mil.find_army(app.selected_army_id)) {
                                app.render_opts.selected_province = fa->location_province;
                                app.selected_nation = fa->owner_nation;
                                app.map_dirty = true;
                            }
                        };
                        auto find_land_partner = [&](std::uint32_t fleet_id, std::uint32_t& out_land_id, std::uint32_t& out_fleet_id) {
                            out_land_id = engine::military::kInvalidMilitaryId;
                            out_fleet_id = engine::military::kInvalidMilitaryId;
                            const auto* sa = app.mil.find_army(fleet_id);
                            if (sa == nullptr || !sa->is_alive()) return;
                            if (sa->domain == engine::military::UnitDomain::Land) {
                                out_land_id = sa->id;
                                out_fleet_id = app.mil.find_available_transport_in_province(sa->owner_nation, sa->location_province);
                            } else if (sa->domain == engine::military::UnitDomain::Naval) {
                                out_fleet_id = sa->id;
                                for (const auto& cand : app.mil.armies()) {
                                    if (cand.is_alive() && cand.domain == engine::military::UnitDomain::Land &&
                                        cand.owner_nation == sa->owner_nation &&
                                        cand.location_province == sa->location_province) {
                                        out_land_id = cand.id;
                                        break;
                                    }
                                }
                            }
                        };

                        if (point_in_button(lx, ly, kMilBtnPrevArmy)) {
                            cycle_alive_army(-1);
                        } else if (point_in_button(lx, ly, kMilBtnNextArmy)) {
                            cycle_alive_army(1);
                        } else if (point_in_button(lx, ly, kMilBtnAnfFleet)) {
                            cycle_transport_fleet();
                        } else if (point_in_button(lx, ly, kMilBtnNavGraph)) {
                            app.show_naval_graph = !app.show_naval_graph;
                        } else if (point_in_button(lx, ly, kMilBtnAnfMove)) {
                            app.mil_target_mode = (app.mil_target_mode == MilTargetMode::Move)
                                                      ? MilTargetMode::None
                                                      : MilTargetMode::Move;
                        } else if (point_in_button(lx, ly, kMilBtnAnfCanc)) {
                            app.mil.cancel_amphibious_operation(app.selected_army_id);
                        } else if (point_in_button(lx, ly, kMilBtnEmbAll) || point_in_button(lx, ly, kMilBtnEmbOne)) {
                            std::uint32_t lid = 0, fid = 0;
                            find_land_partner(app.selected_army_id, lid, fid);
                            if (lid != 0 && fid != 0) {
                                const auto* la = app.mil.find_army(lid);
                                const auto ut = (la && !la->units.empty()) ? la->units[0].type : engine::military::UnitType::Infantry;
                                const int qty = point_in_button(lx, ly, kMilBtnEmbOne) ? 1 : 0;
                                if (app.mil.order_embark(lid, fid, ut, qty).is_ok()) {
                                    app.selected_army_id = fid;
                                }
                            }
                        } else if (point_in_button(lx, ly, kMilBtnDisAll) || point_in_button(lx, ly, kMilBtnDisOne)) {
                            const auto* fa = app.mil.find_army(app.selected_army_id);
                            if (fa && fa->domain == engine::military::UnitDomain::Naval && !fa->embarked_forces.empty()) {
                                const auto& ef = fa->embarked_forces[0];
                                const auto ut = !ef.units.empty() ? ef.units[0].type : engine::military::UnitType::Infantry;
                                const int qty = point_in_button(lx, ly, kMilBtnDisOne) ? 1 : 0;
                                app.mil.order_disembark(fa->id, fa->location_province, ef.army_id, ut, qty);
                            }
                        }
                    } else if (app.mil_tab == MilTab::Battles || app.mil_tab == MilTab::Terrain) {
                        if (point_in_button(lx, ly, kMilBtnLogPrev)) {
                            app.mil_log_page = std::max(0, app.mil_log_page - 1);
                        } else if (point_in_button(lx, ly, kMilBtnLogNext)) {
                            ++app.mil_log_page;
                        } else if (app.mil_tab == MilTab::Terrain) {
                            const std::uint16_t pid = app.render_opts.selected_province;
                            if (pid < app.world.provinces.size()) {
                                const std::uint8_t owner = app.world.provinces[pid].nation_id;
                                if (point_in_button(lx, ly, kMilBtnBuildRail)) {
                                    app.mil.order_railroad_construction(owner, pid);
                                } else if (point_in_button(lx, ly, kMilBtnBuildHarbor)) {
                                    app.mil.order_harbor_construction(owner, pid);
                                }
                            }
                        }
                    }
                    break;
                }

                // 6. Panel simulación
                if (point_in_sim_panel(app, lx, ly)) {
                    if (point_in_button(lx, ly, kSimBtnPlay)) app.sim.toggle_pause();
                    else if (point_in_button(lx, ly, kSimBtnSpeed)) cycle_sim_speed(app);
                    else if (point_in_button(lx, ly, kSimBtnStepH)) app.sim.step_one_hour();
                    else if (point_in_button(lx, ly, kSimBtnStepD)) app.sim.step_one_day();
                    else if (point_in_button(lx, ly, kSimBtnAddEv)) schedule_dev_probe_event(app);
                    else if (point_in_button(lx, ly, kSimBtnReset)) init_simulation_and_economy(app);
                    break;
                }

                // 6b. Panel de IA, Diplomacia, Inteligencia y Doctrina
                if (point_in_ai_panel(app, lx, ly)) {
                    const std::size_t nc = app.world.nations.size();
                    if (point_in_button(lx, ly, kAIBtnTabRes)) { app.ai_tab = AITab::Summary; app.ai_page = 0; }
                    else if (point_in_button(lx, ly, kAIBtnTabDec)) { app.ai_tab = AITab::Decisions; app.ai_page = 0; }
                    else if (point_in_button(lx, ly, kAIBtnTabDip)) { app.ai_tab = AITab::Diplomacy; app.ai_page = 0; }
                    else if (point_in_button(lx, ly, kAIBtnTabInt)) { app.ai_tab = AITab::Intel; app.ai_page = 0; }
                    else if (point_in_button(lx, ly, kAIBtnTabDoc)) { app.ai_tab = AITab::Doctrine; app.ai_page = 0; }
                    else if (point_in_button(lx, ly, kAIBtnNatPrev) && nc > 0U) {
                        app.selected_nation = static_cast<std::uint8_t>((app.selected_nation + nc - 1U) % nc);
                        app.ai_target_nation = static_cast<std::uint8_t>((app.selected_nation + 1U) % nc);
                    } else if (point_in_button(lx, ly, kAIBtnNatNext) && nc > 0U) {
                        app.selected_nation = static_cast<std::uint8_t>((app.selected_nation + 1U) % nc);
                        app.ai_target_nation = static_cast<std::uint8_t>((app.selected_nation + 1U) % nc);
                    } else if (point_in_button(lx, ly, kAIBtnStepD)) {
                        app.sim.step_one_day();
                    } else if (point_in_button(lx, ly, kAIBtnAutoAll)) {
                        app.ai_all_auto = !app.ai_all_auto;
                        for (std::size_t i = 0; i < nc; ++i) {
                            app.ai.set_nation_ai_controlled(static_cast<std::uint8_t>(i),
                                                            app.ai_all_auto ? true : (i != 0U));
                        }
                    } else if (point_in_button(lx, ly, kAIBtnClose)) {
                        app.show_ai_panel = false;
                    } else if (app.ai_tab == AITab::Diplomacy && nc > 1U) {
                        const std::uint8_t other = (app.ai_target_nation != app.selected_nation && app.ai_target_nation < nc)
                                                 ? app.ai_target_nation
                                                 : static_cast<std::uint8_t>((app.selected_nation + 1U) % nc);
                        if (point_in_button(lx, ly, kAIBtnDipWar)) {
                            app.ai.diplomacy().declare_war(app.selected_nation, other, true, "orden directa");
                        } else if (point_in_button(lx, ly, kAIBtnDipPact)) {
                            std::uint32_t pid = 0;
                            app.ai.diplomacy().propose_agreement(app.selected_nation, other,
                                                                 engine::ai::DiplomaticProposalKind::NonAggression, "estabilidad", &pid);
                        } else if (point_in_button(lx, ly, kAIBtnDipAlly)) {
                            std::uint32_t pid = 0;
                            app.ai.diplomacy().propose_agreement(app.selected_nation, other,
                                                                 engine::ai::DiplomaticProposalKind::Alliance, "cooperación", &pid);
                        } else if (point_in_button(lx, ly, kAIBtnDipAcc)) {
                            const auto pend = app.ai.diplomacy().pending_proposals_for(app.selected_nation);
                            if (!pend.empty()) app.ai.diplomacy().accept_proposal(pend[0].proposal_id, "aprobado");
                        }
                    } else if (app.ai_tab == AITab::Intel && nc > 1U) {
                        const std::uint8_t other = (app.ai_target_nation != app.selected_nation && app.ai_target_nation < nc)
                                                 ? app.ai_target_nation
                                                 : static_cast<std::uint8_t>((app.selected_nation + 1U) % nc);
                        std::uint16_t tpid = engine::world::kNoProvince;
                        for (const auto& p : app.world.provinces) {
                            if (p.nation_id == other) { tpid = p.id; break; }
                        }
                        if (point_in_button(lx, ly, kAIBtnIntRec)) {
                            app.ai.intelligence().launch_espionage_op(app.selected_nation, other, tpid, engine::ai::EspionageOpType::MilitaryRecon);
                        } else if (point_in_button(lx, ly, kAIBtnIntEco)) {
                            app.ai.intelligence().launch_espionage_op(app.selected_nation, other, tpid, engine::ai::EspionageOpType::EconomicIntel);
                        } else if (point_in_button(lx, ly, kAIBtnIntCnt)) {
                            app.ai.intelligence().launch_espionage_op(app.selected_nation, app.selected_nation, engine::world::kNoProvince, engine::ai::EspionageOpType::CounterIntel);
                        } else if (point_in_button(lx, ly, kAIBtnIntSab)) {
                            app.ai.intelligence().launch_espionage_op(app.selected_nation, other, tpid, engine::ai::EspionageOpType::Sabotage);
                        }
                    } else if (app.ai_tab == AITab::Decisions || app.ai_tab == AITab::Doctrine) {
                        if (point_in_button(lx, ly, kAIBtnPgPrev)) app.ai_page = std::max(0, app.ai_page - 1);
                        else if (point_in_button(lx, ly, kAIBtnPgNext)) ++app.ai_page;
                    }
                    break;
                }

                // 7. Clic sobre el mapa (órdenes militares o selección de provincia/ejército)
                if (ly >= kTopBarHeight && ly < kTopBarHeight + kMapViewHeight) {
                    int mx = 0, my = 0;
                    logical_to_map_coords(app, lx, ly, mx, my);
                    const std::uint16_t pid = app.world.province_at(mx, my);
                    if (app.mil_target_mode == MilTargetMode::Move &&
                        app.selected_army_id != engine::military::kInvalidMilitaryId) {
                        const auto* sa = app.mil.find_army(app.selected_army_id);
                        if (sa != nullptr && sa->domain == engine::military::UnitDomain::Naval &&
                            pid == engine::world::kNoProvince) {
                            app.mil.issue_naval_move_to_point(sa->id, static_cast<float>(mx), static_cast<float>(my));
                            app.mil_target_mode = MilTargetMode::None;
                            break;
                        } else if (pid != engine::world::kNoProvince) {
                            app.mil.issue_move_order(app.selected_army_id, pid);
                            app.mil_target_mode = MilTargetMode::None;
                            break;
                        }
                    }
                    if (app.mil_target_mode == MilTargetMode::RangedAttack &&
                        pid != engine::world::kNoProvince &&
                        app.selected_army_id != engine::military::kInvalidMilitaryId) {
                        app.mil.issue_ranged_attack(app.selected_army_id, pid);
                        app.mil_target_mode = MilTargetMode::None;
                        break;
                    }

                    // Seleccionar cualquier ejército (terrestre, aéreo o naval) en su posición interpolada.
                    std::uint32_t clicked_dynamic = engine::military::kInvalidMilitaryId;
                    int best_dyn_d2 = 12 * 12;
                    for (const auto& a : app.mil.armies()) {
                        if (!a.is_alive()) continue;
                        const bool is_dynamic = (a.domain == engine::military::UnitDomain::Naval) ||
                                                (a.state == engine::military::OperationalState::InTransit) ||
                                                (a.state == engine::military::OperationalState::Retreating);
                        if (!is_dynamic) continue;
                        float wx = 0.0f, wy = 0.0f;
                        app.mil.army_world_position(a, app.sim.current_time(), wx, wy);
                        int sx = 0, sy = 0;
                        app.camera.world_to_screen(wx, wy, sx, sy);
                        const int dx = lx - sx;
                        const int dy = (ly - kTopBarHeight) - sy;
                        const int d2 = dx * dx + dy * dy;
                        if (d2 <= best_dyn_d2) {
                            best_dyn_d2 = d2;
                            clicked_dynamic = a.id;
                        }
                    }
                    if (clicked_dynamic != engine::military::kInvalidMilitaryId) {
                        app.selected_army_id = clicked_dynamic;
                        if (const auto* cs = app.mil.find_army(clicked_dynamic)) {
                            app.selected_nation = cs->owner_nation;
                            if (cs->location_province < app.world.provinces.size() &&
                                cs->location_province != app.render_opts.selected_province) {
                                app.render_opts.selected_province = cs->location_province;
                                app.map_dirty = true;
                            }
                        }
                        if (pid == engine::world::kNoProvince) {
                            break;
                        }
                    }

                    if (pid != app.render_opts.selected_province) {
                        app.render_opts.selected_province = pid;
                        app.info_page = 0;
                        app.map_dirty = true;
                    }
                    if (pid != engine::world::kNoProvince && pid < app.world.provinces.size()) {
                        app.selected_nation = app.world.provinces[pid].nation_id;
                        if (clicked_dynamic == engine::military::kInvalidMilitaryId) {
                            const auto here = app.mil.armies_in_province(pid);
                            if (!here.empty()) {
                                std::size_t next_idx = 0;
                                for (std::size_t hi = 0; hi < here.size(); ++hi) {
                                    if (here[hi] == app.selected_army_id) {
                                        next_idx = (hi + 1U) % here.size();
                                        break;
                                    }
                                }
                                app.selected_army_id = here[next_idx];
                            }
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

    // Actualizar provincia bajo el cursor solo cuando está sobre el mapa visible.
    std::uint16_t new_hover = engine::world::kNoProvince;
    if (!app.show_scenario_panel &&
        app.mouse_ly >= kTopBarHeight && app.mouse_ly < (kTopBarHeight + kMapViewHeight) &&
        app.mouse_lx >= 0 && app.mouse_lx < kLogicalWidth &&
        !point_in_sim_panel(app, app.mouse_lx, app.mouse_ly) &&
        !point_in_info_panel(app, app.mouse_lx, app.mouse_ly) &&
        !point_in_mil_panel(app, app.mouse_lx, app.mouse_ly) &&
        !point_in_ai_panel(app, app.mouse_lx, app.mouse_ly) &&
        !point_in_econ_panel(app, app.mouse_lx, app.mouse_ly)) {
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
        return engine::core::Error::make(engine::core::ErrorCode::InvalidArgument, "Estado nulo");
    }

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        return engine::core::Error::make(engine::core::ErrorCode::PlatformFailure, "Error en SDL_Init");
    }

    Uint32 win_flags = SDL_WINDOW_SHOWN;
#if !defined(__EMSCRIPTEN__)
    win_flags |= SDL_WINDOW_RESIZABLE;
#endif
    app->window = SDL_CreateWindow(
        engine::localization::tr(engine::localization::StringId::AppTitle),
        SDL_WINDOWPOS_CENTERED,
        SDL_WINDOWPOS_CENTERED,
        kWindowWidth,
        kWindowHeight,
        win_flags);
    if (app->window == nullptr) {
        SDL_Quit();
        return engine::core::Error::make(engine::core::ErrorCode::PlatformFailure, "Error al crear ventana SDL");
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
        return engine::core::Error::make(engine::core::ErrorCode::PlatformFailure, "Error al crear renderizador SDL");
    }

    SDL_RendererInfo info = {};
    if (SDL_GetRendererInfo(app->renderer, &info) == 0 && info.name != nullptr) {
        app->renderer_name = info.name;
    } else {
        app->renderer_name = app->software_renderer ? "software" : "desconocido";
    }

    SDL_RenderSetLogicalSize(app->renderer, kLogicalWidth, kLogicalHeight);
    SDL_RenderSetIntegerScale(app->renderer, SDL_TRUE);

    app->map_texture = SDL_CreateTexture(
        app->renderer,
        SDL_PIXELFORMAT_RGBA32,
        SDL_TEXTUREACCESS_STREAMING,
        kMapWidth,
        kMapHeight);
    if (app->map_texture == nullptr) {
        ENGINE_LOG_ERROR("gfx", "Error al crear textura del mapa: %s", SDL_GetError());
        return engine::core::Error::make(engine::core::ErrorCode::PlatformFailure, "Error en SDL_CreateTexture");
    }
#if SDL_VERSION_ATLEAST(2, 0, 12)
    SDL_SetTextureScaleMode(app->map_texture, SDL_ScaleModeNearest);
#endif
    SDL_SetTextureBlendMode(app->map_texture, SDL_BLENDMODE_NONE);

    // Cargar paquete offline de Alemania (sin conexión en tiempo de ejecución).
    const char* kGeoPaths[] = {"data/germany.ifgeo", "../data/germany.ifgeo", "/data/germany.ifgeo"};
    for (const char* gp : kGeoPaths) {
        if (engine::geo::load_geopack_from_file(gp, app->real_pack).is_ok()) {
            app->real_pack_loaded = true;
            ENGINE_LOG_INFO(
                "geo",
                "Paquete geográfico cargado desde '%s' (%zu bytes, %.1f ms, %zu épocas, %zu fuentes)",
                gp,
                app->real_pack.file_size_bytes,
                static_cast<double>(app->real_pack.load_time_us) / 1000.0,
                app->real_pack.periods.size(),
                app->real_pack.sources.size());
            break;
        }
    }

    bool ok = false;
    if (app->real_pack_loaded) {
        ok = load_real_scenario(*app, 2026, engine::geo::AdminDetailLevel::Admin1);
    }
    if (!ok) {
        ENGINE_LOG_WARN("geo", "Paquete real no disponible; iniciando en modo procedural");
        if (!regenerate_world(*app, kCuratedSeeds[0])) {
            return engine::core::Error::make(engine::core::ErrorCode::PlatformFailure, "Error al generar mundo inicial");
        }
    }

    return engine::core::Error::ok();
}

void draw_halo_text(
    SDL_Renderer* renderer,
    int x,
    int y,
    const char* text,
    engine::graphics::Color fg,
    engine::graphics::Color bg,
    int tracked_step = 6) noexcept {
    const char* ptr = text;
    int cx = x;
    while (*ptr != '\0') {
        const char* prev = ptr;
        (void)engine::platform::next_utf8_codepoint(ptr);
        char single[8] = {};
        const std::size_t n = static_cast<std::size_t>(ptr - prev);
        if (n < sizeof(single)) {
            std::memcpy(single, prev, n);
            single[n] = '\0';
            draw_bitmap_text(renderer, cx - 1, y, single, bg, 1);
            draw_bitmap_text(renderer, cx + 1, y, single, bg, 1);
            draw_bitmap_text(renderer, cx, y - 1, single, bg, 1);
            draw_bitmap_text(renderer, cx, y + 1, single, bg, 1);
            draw_bitmap_text(renderer, cx, y, single, fg, 1);
        }
        cx += tracked_step;
    }
}

void render_real_map_overlays(const IronFrontApp& app, int ox, int oy) noexcept {
    using engine::graphics::Color;
    constexpr Color kInkShadow{16, 20, 18, 255};
    constexpr Color kTextCream{228, 220, 198, 255};
    constexpr Color kTextBrass{226, 192, 102, 255};
    constexpr Color kCapGold{234, 196, 88, 255};

    const auto* period = active_real_period(app);
    if (period == nullptr) return;
    const int zoom = app.camera.zoom();

    // 1. Marcadores de recursos naturales verificados (BGR / Eurostat)
    if (app.real_layers.show_resources) {
        for (const auto& rm : app.real_ctx.resources) {
            if (rm.resource_idx >= period->resources.size()) continue;
            const auto& rf = period->resources[rm.resource_idx];
            // A zoom 1x mostramos explotaciones activas y yacimientos principales; a 2x+ mostramos todos.
            if (zoom == 1 && rf.nature == engine::geo::ResourceDataNature::SectorAvailability) {
                continue;
            }
            int sx = 0, sy = 0;
            app.camera.world_to_screen(static_cast<float>(rm.mx), static_cast<float>(rm.my), sx, sy);
            const int px = ox + sx;
            const int py = oy + kTopBarHeight + sy;

            Color rc{180, 180, 180, 255};
            switch (rf.category) {
                case engine::geo::NaturalResourceCategory::Coal:        rc = Color{52, 52, 56, 255}; break;
                case engine::geo::NaturalResourceCategory::Oil:         rc = Color{216, 152, 56, 255}; break;
                case engine::geo::NaturalResourceCategory::NaturalGas:  rc = Color{86, 188, 196, 255}; break;
                case engine::geo::NaturalResourceCategory::Iron:        rc = Color{186, 94, 72, 255}; break;
                case engine::geo::NaturalResourceCategory::Copper:      rc = Color{204, 118, 68, 255}; break;
                case engine::geo::NaturalResourceCategory::PotashSalt:  rc = Color{216, 212, 194, 255}; break;
                case engine::geo::NaturalResourceCategory::Forestry:    rc = Color{66, 128, 72, 255}; break;
                case engine::geo::NaturalResourceCategory::Agriculture: rc = Color{168, 178, 82, 255}; break;
                case engine::geo::NaturalResourceCategory::Fishery:     rc = Color{98, 154, 210, 255}; break;
                default: break;
            }
            const bool active_mine = (rf.nature == engine::geo::ResourceDataNature::ActiveMine);
            const SDL_Rect bg{px - 2, py - 2, 5, 5};
            const SDL_Rect fg{px - 1, py - 1, 3, 3};
            set_color(app.renderer, active_mine ? kCapGold : kInkShadow);
            SDL_RenderFillRect(app.renderer, &bg);
            set_color(app.renderer, rc);
            SDL_RenderFillRect(app.renderer, &fg);
        }
    }

    // 2. Etiquetas de Estados federados / País (evitar saturación en modo 401 Kreise sin zoom)
    if (app.show_labels && (app.real_detail != engine::geo::AdminDetailLevel::Admin2 || zoom >= 3)) {
        for (const engine::world::Nation& nation : app.world.nations) {
            if (nation.provinces.empty()) continue;
            // En Estados + zoom 1x la capital Berlín ya muestra su estrella y rótulo dorado
            if (app.real_detail == engine::geo::AdminDetailLevel::Admin1 &&
                zoom == 1 && app.real_layers.show_cities && nation.name == "Berlin") {
                continue;
            }
            int lx = 0, ly = 0;
            app.camera.world_to_screen(nation.center_x, nation.center_y, lx, ly);
            if (app.real_detail == engine::geo::AdminDetailLevel::Admin1 && nation.name == "Brandenburg") {
                ly += 11;
            }
            const char* name = nation.name.c_str();
            const int glyphs = engine::platform::utf8_glyph_count(name);
            const int text_w = std::max(0, glyphs * 6 - 1);
            const bool is_sel = (nation.id == app.selected_nation);
            draw_halo_text(
                app.renderer,
                ox + lx - text_w / 2,
                oy + kTopBarHeight + ly - 4,
                name,
                is_sel ? kTextBrass : kTextCream,
                kInkShadow,
                6);
        }
    }

    // 3. Ciudades reales y capital nacional (Berlín)
    if (app.real_layers.show_cities) {
        for (const auto& cm : app.real_ctx.cities) {
            if (cm.city_idx >= period->cities.size()) continue;
            const auto& city = period->cities[cm.city_idx];
            if (!city.is_national_capital && !city.is_regional_capital && zoom < 2) {
                continue;
            }
            int sx = 0, sy = 0;
            app.camera.world_to_screen(static_cast<float>(cm.mx), static_cast<float>(cm.my), sx, sy);
            const int px = ox + sx;
            const int py = oy + kTopBarHeight + sy;

            if (city.is_national_capital) {
                const SDL_Rect r0{px - 3, py - 3, 7, 7};
                const SDL_Rect r1{px - 2, py - 2, 5, 5};
                const SDL_Rect r2{px - 1, py - 1, 3, 3};
                set_color(app.renderer, kInkShadow);
                SDL_RenderFillRect(app.renderer, &r0);
                set_color(app.renderer, kCapGold);
                SDL_RenderFillRect(app.renderer, &r1);
                set_color(app.renderer, kInkShadow);
                SDL_RenderFillRect(app.renderer, &r2);
                if (app.show_labels) {
                    draw_halo_text(app.renderer, px + 5, py - 4, city.name.c_str(), kCapGold, kInkShadow, 6);
                }
            } else {
                const SDL_Rect r0{px - 2, py - 2, 5, 5};
                const SDL_Rect r1{px - 1, py - 1, 3, 3};
                set_color(app.renderer, kInkShadow);
                SDL_RenderFillRect(app.renderer, &r0);
                set_color(app.renderer, kTextCream);
                SDL_RenderFillRect(app.renderer, &r1);
                const bool show_hamburg = (city.name == "Hamburgo" || city.name == "Hamburg") &&
                    (zoom >= 2 || app.real_detail != engine::geo::AdminDetailLevel::Admin1);
                if (app.show_labels && (zoom >= 2 || show_hamburg ||
                                        city.name == "Múnich" || city.name == "Colonia" || city.name == "Fráncfort" ||
                                        city.name == "Frankfurt")) {
                    draw_halo_text(app.renderer, px + 4, py - 3, city.name.c_str(), kTextCream, kInkShadow, 6);
                }
            }
        }
    }
}

void render_scenario_modal(const IronFrontApp& app, int ox, int oy) noexcept {
    if (!app.show_scenario_panel) return;
    using engine::graphics::Color;
    constexpr Color kModalBg{18, 22, 24, 255};
    constexpr Color kPanelBorder{98, 108, 96, 255};
    constexpr Color kBtnIdle{32, 38, 42, 255};
    constexpr Color kBtnActive{74, 92, 68, 255};
    constexpr Color kTextCream{224, 214, 190, 255};
    constexpr Color kTextMuted{152, 162, 154, 255};
    constexpr Color kTextBrass{218, 184, 98, 255};
    constexpr Color kTextWarn{228, 114, 94, 255};
    constexpr Color kTextGood{136, 198, 132, 255};

    const SDL_Rect box{ox + kScenX, oy + kScenY, kScenW, kScenH};
    set_color(app.renderer, kModalBg);
    SDL_RenderFillRect(app.renderer, &box);
    set_color(app.renderer, kTextBrass);
    SDL_RenderDrawRect(app.renderer, &box);
    SDL_RenderDrawLine(app.renderer, ox + kScenX, oy + kScenY + 18, ox + kScenX + kScenW, oy + kScenY + 18);

    draw_bitmap_text(app.renderer, ox + kScenX + 8, oy + kScenY + 6,
                     "SELECTOR DE MODO Y ESCENARIO (100% SIN CONEXIÓN)", kTextBrass, 1);

    auto draw_mbtn = [&](const HudButton& b, bool active, Color txt, bool disabled = false) {
        const HudButton s{b.x + ox, b.y + oy, b.w, b.h, b.label};
        draw_button(app.renderer, s, active, kBtnIdle, kBtnActive, kPanelBorder, txt, disabled);
    };

    draw_mbtn(kScenBtnClose, false, kTextCream);
    draw_mbtn(kScenBtnModeProc, app.draft_mode == engine::geo::WorldGenerationMode::Procedural, kTextCream);
    draw_mbtn(kScenBtnModeReal, app.draft_mode == engine::geo::WorldGenerationMode::RealWorld, kTextBrass);

    if (app.draft_mode == engine::geo::WorldGenerationMode::RealWorld) {
        draw_bitmap_text(app.renderer, ox + kScenX + 10, oy + kScenY + 53, "BUSCAR PAÍS:", kTextCream, 1);
        const SDL_Rect sb{ox + kScenBtnSearchBox.x, oy + kScenBtnSearchBox.y, kScenBtnSearchBox.w, kScenBtnSearchBox.h};
        set_color(app.renderer, app.country_search_focused ? Color{44, 52, 56, 255} : Color{26, 32, 34, 255});
        SDL_RenderFillRect(app.renderer, &sb);
        set_color(app.renderer, app.country_search_focused ? kTextBrass : kPanelBorder);
        SDL_RenderDrawRect(app.renderer, &sb);
        const char* search_disp = app.country_search.empty()
            ? (app.country_search_focused ? "_" : "ALEMANIA (ESCRIBE...)")
            : app.country_search.c_str();
        draw_bitmap_text(app.renderer, sb.x + 5, sb.y + 4, search_disp,
                         app.country_search.empty() ? kTextMuted : kTextCream, 1, sb.w - 8);
        draw_mbtn(kScenBtnSearchClr, false, kTextMuted);

        const SDL_Rect cr{ox + kScenBtnCountryDE.x, oy + kScenBtnCountryDE.y, kScenBtnCountryDE.w, kScenBtnCountryDE.h};
        if (country_matches_search(app) && app.real_pack_loaded) {
            set_color(app.renderer, kBtnActive);
            SDL_RenderFillRect(app.renderer, &cr);
            set_color(app.renderer, kTextBrass);
            SDL_RenderDrawRect(app.renderer, &cr);
            draw_bitmap_text(app.renderer, cr.x + 6, cr.y + 4,
                             "ALEMANIA (DEU) - DISPONIBLE [PAÍS, 16 ESTADOS, 401 DISTRITOS]", kTextCream, 1, cr.w - 12);
            draw_bitmap_text(app.renderer, cr.x + 6, cr.y + 13,
                             "AVISO: SOLO ALEMANIA IMPLEMENTADA; COBERTURA MUNDIAL NO SIMULADA.", kTextBrass, 1, cr.w - 12);
        } else {
            set_color(app.renderer, Color{34, 24, 24, 255});
            SDL_RenderFillRect(app.renderer, &cr);
            set_color(app.renderer, kTextWarn);
            SDL_RenderDrawRect(app.renderer, &cr);
            draw_bitmap_text(app.renderer, cr.x + 6, cr.y + 7,
                             "SIN COINCIDENCIAS DISPONIBLES (SOLO ALEMANIA EN ESTA VERSIÓN).", kTextWarn, 1, cr.w - 12);
        }

        draw_bitmap_text(app.renderer, ox + kScenX + 10, oy + kScenY + 100, "ÉPOCA HISTÓRICA VERIFICADA:", kTextBrass, 1);
        draw_mbtn(kScenBtnYear2026, app.draft_year == 2026, kTextCream);
        draw_mbtn(kScenBtnYear1989, app.draft_year == 1989, kTextCream);
        draw_mbtn(kScenBtnYear1936, app.draft_year == 1936, kTextCream);
        draw_mbtn(kScenBtnYear1914, app.draft_year == 1914, kTextCream);

        const auto* dp = draft_real_period(app);
        if (dp != nullptr) {
            char val_line[96];
            std::snprintf(val_line, sizeof(val_line), "VALIDEZ: %s | %s", dp->validity_date.c_str(), dp->title_es.c_str());
            draw_bitmap_text(app.renderer, ox + kScenX + 10, oy + kScenY + 134, val_line, kTextGood, 1, kScenW - 20);
            draw_bitmap_text(app.renderer, ox + kScenX + 10, oy + kScenY + 144, dp->historical_note_es.c_str(), kTextMuted, 1, kScenW - 20);

            draw_bitmap_text(app.renderer, ox + kScenX + 10, oy + kScenY + 157, "NIVEL DE DETALLE TERRITORIAL:", kTextBrass, 1);
            draw_mbtn(kScenBtnLvl0, app.draft_detail == engine::geo::AdminDetailLevel::Country, kTextCream,
                      !dp->supports_level(engine::geo::AdminDetailLevel::Country));
            draw_mbtn(kScenBtnLvl1, app.draft_detail == engine::geo::AdminDetailLevel::Admin1, kTextCream,
                      !dp->supports_level(engine::geo::AdminDetailLevel::Admin1));
            draw_mbtn(kScenBtnLvl2, app.draft_detail == engine::geo::AdminDetailLevel::Admin2, kTextCream,
                      !dp->supports_level(engine::geo::AdminDetailLevel::Admin2));
            draw_mbtn(kScenBtnLvl3, app.draft_detail == engine::geo::AdminDetailLevel::SubdividedApprox, kTextBrass,
                      !dp->supports_level(engine::geo::AdminDetailLevel::SubdividedApprox));

            const char* note_lvl = (app.draft_detail == engine::geo::AdminDetailLevel::SubdividedApprox)
                ? "*AVISO: SUBDIVISIÓN APROXIMADA EN CUADRÍCULA (NO OFICIAL)."
                : "DIVISIONES ADMINISTRATIVAS AUTÉNTICAS SEGÚN DATOS DISPONIBLES.";
            draw_bitmap_text(app.renderer, ox + kScenX + 10, oy + kScenY + 190, note_lvl,
                             (app.draft_detail == engine::geo::AdminDetailLevel::SubdividedApprox) ? kTextWarn : kTextMuted,
                             1, kScenW - 20);
        }

        const HudButton gbtn{
            kScenBtnGeomToggle.x, kScenBtnGeomToggle.y, kScenBtnGeomToggle.w, kScenBtnGeomToggle.h,
            app.draft_use_orig_geom ? "GEOM: ORIGINAL (PRECISA)" : "GEOM: SIMPLIFICADA (RÁPIDA)"
        };
        draw_mbtn(gbtn, app.draft_use_orig_geom, kTextCream);
        draw_mbtn(kScenBtnOpenSrc, false, kTextBrass);
        draw_mbtn(kScenBtnApply, true, kTextCream, !app.real_pack_loaded);
    } else {
        draw_bitmap_text(app.renderer, ox + kScenX + 10, oy + kScenY + 54,
                         "GENERADOR PROCEDURAL INDEPENDIENTE (CONTINENTES Y NACIONES FICTICIAS)", kTextBrass, 1);
        char sbuf[64];
        std::snprintf(sbuf, sizeof(sbuf), "SEMILLA ACTUAL: %llu (40 PROVINCIAS, 6 NACIONES)",
                      static_cast<unsigned long long>(app.current_seed));
        draw_bitmap_text(app.renderer, ox + kScenX + 10, oy + kScenY + 68, sbuf, kTextCream, 1);
        draw_mbtn(kScenBtnSeedPrev, false, kTextCream);
        draw_mbtn(kScenBtnSeedNext, false, kTextCream);
        draw_mbtn(kScenBtnSeedRand, false, kTextBrass);
        draw_bitmap_text(app.renderer, ox + kScenX + 10, oy + kScenY + 114,
                         "EL MODO PROCEDURAL SE MANTIENE AISLADO DE LOS DATOS REALES.", kTextMuted, 1);
        draw_mbtn(kScenBtnApply, true, kTextCream);
    }
}

void render_info_panel(const IronFrontApp& app, int ox, int oy) noexcept {
    if (!app.show_info_panel) return;
    using engine::graphics::Color;
    constexpr Color kBarBg{20, 24, 26, 255};
    constexpr Color kBarBorder{64, 72, 68, 255};
    constexpr Color kBtnIdle{32, 38, 42, 255};
    constexpr Color kBtnActive{74, 92, 68, 255};
    constexpr Color kTextCream{222, 212, 188, 255};
    constexpr Color kTextMuted{152, 162, 154, 255};
    constexpr Color kTextBrass{214, 180, 96, 255};
    constexpr Color kTextWarn{228, 108, 92, 255};
    constexpr Color kTextGood{136, 198, 132, 255};

    const SDL_Rect panel{ox + kInfoPanelX, oy + kInfoPanelY, kInfoPanelW, kInfoPanelH};
    set_color(app.renderer, kBarBg);
    SDL_RenderFillRect(app.renderer, &panel);
    set_color(app.renderer, kBarBorder);
    SDL_RenderDrawRect(app.renderer, &panel);
    SDL_RenderDrawLine(app.renderer, ox + kInfoPanelX, oy + kInfoPanelY + 15, ox + kInfoPanelX + kInfoPanelW, oy + kInfoPanelY + 15);

    draw_bitmap_text(app.renderer, ox + kInfoPanelX + 6, oy + kInfoPanelY + 5,
                     "INSPECTOR Y FUENTES REALES", kTextBrass, 1);

    auto draw_ibtn = [&](const HudButton& b, bool active, Color tc) {
        const HudButton s{b.x + ox, b.y + oy, b.w, b.h, b.label};
        draw_button(app.renderer, s, active, kBtnIdle, kBtnActive, kBarBorder, tc);
    };
    draw_ibtn(kInfoBtnTabReg, app.info_tab == InfoTab::Region, kTextCream);
    draw_ibtn(kInfoBtnTabRes, app.info_tab == InfoTab::Resources, kTextCream);
    draw_ibtn(kInfoBtnTabSrc, app.info_tab == InfoTab::Sources, kTextBrass);
    draw_ibtn(kInfoBtnPrevPg, false, kTextCream);
    draw_ibtn(kInfoBtnNextPg, false, kTextCream);

    SDL_RenderDrawLine(app.renderer, ox + kInfoPanelX + 4, oy + kInfoPanelY + 35, ox + kInfoPanelX + kInfoPanelW - 4, oy + kInfoPanelY + 35);

    const int tx = ox + kInfoPanelX + 6;
    const int maxw = kInfoPanelW - 12;

    if (app.info_tab == InfoTab::Sources) {
        if (!app.real_pack_loaded || app.real_pack.sources.empty()) {
            draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 44, "SIN FUENTES CARGADAS.", kTextMuted, 1);
            return;
        }
        const std::size_t idx = static_cast<std::size_t>(app.info_page) % app.real_pack.sources.size();
        const auto& src = app.real_pack.sources[idx];
        char hdr[48];
        std::snprintf(hdr, sizeof(hdr), "FUENTE %zu/%zu: %s", idx + 1U, app.real_pack.sources.size(), src.id.c_str());
        draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 40, hdr, kTextBrass, 1, maxw);
        draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 54, src.name.c_str(), kTextCream, 1, maxw);
        draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 68, src.institution.c_str(), kTextMuted, 1, maxw);

        char l1[96], l2[96], l3[96];
        std::snprintf(l1, sizeof(l1), "LICENCIA: %s", src.license.c_str());
        std::snprintf(l2, sizeof(l2), "PUB: %s | CONS: %s", src.publication_date.c_str(), src.access_date.c_str());
        std::snprintf(l3, sizeof(l3), "NIVEL: %s", src.detail_level.c_str());
        draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 84, l1, kTextGood, 1, maxw);
        draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 98, l2, kTextCream, 1, maxw);
        draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 112, l3, kTextCream, 1, maxw);
        draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 128, "COBERTURA:", kTextBrass, 1, maxw);
        draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 140, src.coverage.c_str(), kTextCream, 1, maxw);
        draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 158, "LIMITACIONES DOCUMENTADAS:", kTextWarn, 1, maxw);
        // Envolver texto largo manualmente cada ~43 glifos
        const std::string& lim = src.limitations;
        for (int row = 0; row < 5; ++row) {
            const std::size_t off = static_cast<std::size_t>(row) * 42U;
            if (off >= lim.size()) break;
            const std::string slice = lim.substr(off, 42U);
            draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 172 + row * 12, slice.c_str(), kTextMuted, 1, maxw);
        }
        return;
    }

    if (app.mode != engine::geo::WorldGenerationMode::RealWorld) {
        draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 44,
                         "MODO PROCEDURAL ACTIVO (MUNDO FICTICIO).", kTextCream, 1, maxw);
        draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 60,
                         "PULSA ESCEN PARA CAMBIAR A ALEMANIA REAL.", kTextBrass, 1, maxw);
        return;
    }

    const auto* period = active_real_period(app);
    if (period == nullptr) return;

    const std::uint16_t pid = (app.render_opts.selected_province != engine::world::kNoProvince)
        ? app.render_opts.selected_province
        : (app.render_opts.hovered_province != engine::world::kNoProvince
            ? app.render_opts.hovered_province
            : std::uint16_t{0});

    const auto* reg = find_real_region_for_province(*period, app.real_ctx, pid);
    const auto* bind = app.real_ctx.find_binding(pid);
    if (reg == nullptr) {
        draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 44, "HAZ CLIC EN UNA REGIÓN DEL MAPA.", kTextMuted, 1, maxw);
        return;
    }

    if (app.info_tab == InfoTab::Region) {
        char head[96], sub[96];
        std::snprintf(head, sizeof(head), "%s (%s)", reg->name.c_str(), reg->official_code.c_str());
        std::snprintf(sub, sizeof(sub), "%s | VECINOS:%zu | %s",
                      reg->admin_type.c_str(),
                      (pid < app.world.provinces.size()) ? app.world.provinces[pid].neighbors.size() : 0U,
                      reg->is_coastal ? "COSTA" : "INTERIOR");
        draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 40, head, kTextBrass, 1, maxw);
        draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 52, sub, kTextMuted, 1, maxw);

        int ycur = oy + kInfoPanelY + 66;
        if (bind != nullptr && bind->is_approximation) {
            draw_bitmap_text(app.renderer, tx, ycur, "AVISO: SUBDIVISIÓN APROXIMADA (NO OFICIAL)", kTextWarn, 1, maxw);
            ycur += 12;
        }

        const struct {
            const char* label;
            engine::geo::RegionalStatIndex idx;
        } kRows[] = {
            {"POBLACIÓN", engine::geo::RegionalStatIndex::Population},
            {"ÁREA", engine::geo::RegionalStatIndex::AreaKm2},
            {"DENSIDAD", engine::geo::RegionalStatIndex::PopDensityKm2},
            {"PIB", engine::geo::RegionalStatIndex::GdpMioEur},
            {"VAB IND/MIN", engine::geo::RegionalStatIndex::IndustryGvaMioEur},
            {"VAB AGRIC.", engine::geo::RegionalStatIndex::AgriGvaMioEur},
            {"BOSQUES", engine::geo::RegionalStatIndex::ForestKm2},
            {"CULTIVOS", engine::geo::RegionalStatIndex::CroplandKm2},
            {"URBANO", engine::geo::RegionalStatIndex::UrbanKm2},
        };
        for (const auto& item : kRows) {
            char line[96];
            const auto& st = reg->stat(item.idx);
            format_stat_line(item.label, st, line, sizeof(line));
            draw_bitmap_text(app.renderer, tx, ycur, line, st.known ? kTextCream : kTextMuted, 1, maxw);
            ycur += 13;
        }

        const auto* pe = app.econ.province_economy(pid);
        if (pe != nullptr) {
            char eline[96];
            std::snprintf(eline, sizeof(eline), "JUEGO-> %s:%lld (%d%%) +%lld$",
                          engine::economy::resource_name_es(pe->primary_resource),
                          static_cast<long long>(pe->effective_production),
                          static_cast<int>(pe->modifier_pct),
                          static_cast<long long>(pe->tax_income));
            draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 244, eline, kTextGood, 1, maxw);
        }
    } else if (app.info_tab == InfoTab::Resources) {
        std::vector<const engine::geo::GeoResourceFeature*> hits;
        for (const auto& rf : period->resources) {
            if (rf.region_id_l1 == reg->id || rf.region_id_l2 == reg->id ||
                reg->detail_level == engine::geo::AdminDetailLevel::Country) {
                hits.push_back(&rf);
            }
        }
        char hdr[96];
        std::snprintf(hdr, sizeof(hdr), "RECURSOS EN %s (%zu REG.)", reg->name.c_str(), hits.size());
        draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 40, hdr, kTextBrass, 1, maxw);

        if (hits.empty()) {
            draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 58,
                             "SIN REGISTROS PUNTUALES EN BGR PARA ESTE DISTRITO.", kTextMuted, 1, maxw);
            draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 72,
                             "SELECCIONA EL LAND O PULSA 'PAÍS' PARA VER TOTALES.", kTextMuted, 1, maxw);
        } else {
            const std::size_t per_pg = 7U;
            const std::size_t max_pg = (hits.size() + per_pg - 1U) / per_pg;
            const std::size_t pg = static_cast<std::size_t>(app.info_page) % max_pg;
            const std::size_t start = pg * per_pg;
            for (std::size_t k = 0; k < per_pg && (start + k) < hits.size(); ++k) {
                const auto* rf = hits[start + k];
                const int ry = oy + kInfoPanelY + 56 + static_cast<int>(k) * 26;
                draw_bitmap_text(app.renderer, tx, ry, rf->name.c_str(), kTextCream, 1, maxw);
                char meta[96];
                if (rf->has_numeric_value) {
                    char nv[24];
                    format_compact_number(rf->numeric_value, nv, sizeof(nv));
                    std::snprintf(meta, sizeof(meta), "%s | %s %s (%s)",
                                  engine::geo::resource_nature_name_es(rf->nature),
                                  nv, rf->unit.c_str(), rf->ref_year.c_str());
                } else {
                    std::snprintf(meta, sizeof(meta), "%s | %s (%s)",
                                  engine::geo::resource_nature_name_es(rf->nature),
                                  rf->qualitative_grade.c_str(), rf->ref_year.c_str());
                }
                const Color nc = (rf->nature == engine::geo::ResourceDataNature::ActiveMine ||
                                  rf->nature == engine::geo::ResourceDataNature::AnnualProduction)
                    ? kTextGood
                    : (rf->nature == engine::geo::ResourceDataNature::InactiveHistorical ? kTextWarn : kTextMuted);
                draw_bitmap_text(app.renderer, tx, ry + 10, meta, nc, 1, maxw);
            }
            char pgl[48];
            std::snprintf(pgl, sizeof(pgl), "PÁGINA %zu/%zu (< >)", pg + 1U, max_pg);
            draw_bitmap_text(app.renderer, tx, oy + kInfoPanelY + 246, pgl, kTextBrass, 1);
        }
    }
}

bool on_update(double delta_seconds, void* user_data) noexcept {
    auto* app = static_cast<IronFrontApp*>(user_data);
    if (app == nullptr) return false;

    poll_events(*app);
    if (app->quit) return false;

    const float speed = kPanSpeedPxPerSec / static_cast<float>(app->camera.zoom());
    const float dt = static_cast<float>(delta_seconds);
    if (app->pan_left)  app->camera.move(-speed * dt, 0.0f);
    if (app->pan_right) app->camera.move(speed * dt, 0.0f);
    if (app->pan_up)    app->camera.move(0.0f, -speed * dt);
    if (app->pan_down)  app->camera.move(0.0f, speed * dt);

    const float half_vw = (static_cast<float>(kLogicalWidth) * 0.5f) / static_cast<float>(app->camera.zoom());
    const float half_vh = (static_cast<float>(kMapViewHeight) * 0.5f) / static_cast<float>(app->camera.zoom());
    app->camera.clamp_to_bounds(
        half_vw,
        half_vh,
        static_cast<float>(kMapWidth) - half_vw,
        static_cast<float>(kMapHeight) - half_vh);

    if (app->mil.consume_map_dirty_flag()) {
        app->map_dirty = true;
    }
    if (app->map_dirty) {
        upload_baked_map(*app);
    }

    app->sim.update(delta_seconds);
    if (app->mil.consume_map_dirty_flag()) {
        app->map_dirty = true;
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
    constexpr Color kOceanFill{26, 44, 60, 255};
    constexpr Color kBarBg{22, 26, 28, 255};
    constexpr Color kBarBorder{58, 66, 62, 255};
    constexpr Color kBtnIdle{32, 38, 42, 255};
    constexpr Color kBtnActive{74, 92, 68, 255};
    constexpr Color kTextCream{222, 212, 188, 255};
    constexpr Color kTextMuted{152, 162, 154, 255};
    constexpr Color kTextBrass{214, 180, 96, 255};
    constexpr Color kTextGood{136, 198, 132, 255};
    constexpr Color kTextWarn{228, 108, 92, 255};
    constexpr Color kInkShadow{18, 20, 18, 255};

    set_color(app->renderer, kOuterDark);
    SDL_RenderClear(app->renderer);

    const int ox = (app->display_scale_pref == 1) ? ((app->window_w - kLogicalWidth) / 2) : 0;
    const int oy = (app->display_scale_pref == 1) ? ((app->window_h - kLogicalHeight) / 2) : 0;

    // 1. Mapa cacheado
    const SDL_Rect map_clip{ox, oy + kTopBarHeight, kLogicalWidth, kMapViewHeight};
    set_color(app->renderer, kOceanFill);
    SDL_RenderFillRect(app->renderer, &map_clip);
    SDL_RenderSetClipRect(app->renderer, &map_clip);

    int map_sx = 0, map_sy = 0;
    app->camera.world_to_screen(0.0f, 0.0f, map_sx, map_sy);
    const int zoom = app->camera.zoom();
    const SDL_Rect dst{ox + map_sx, oy + kTopBarHeight + map_sy, kMapWidth * zoom, kMapHeight * zoom};
    SDL_RenderCopy(app->renderer, app->map_texture, nullptr, &dst);

    if (app->mode == engine::geo::WorldGenerationMode::RealWorld) {
        render_real_map_overlays(*app, ox, oy);
    } else if (app->show_labels) {
        for (const engine::world::Nation& nation : app->world.nations) {
            if (nation.provinces.empty()) continue;
            int lx = 0, ly = 0;
            app->camera.world_to_screen(nation.center_x, nation.center_y, lx, ly);
            const char* name = nation.name.c_str();
            const int glyphs = engine::platform::utf8_glyph_count(name);
            const int text_w = std::max(0, glyphs * 7 - 2);
            const bool is_sel = (nation.id == app->selected_nation);
            draw_halo_text(
                app->renderer,
                ox + lx - text_w / 2,
                oy + kTopBarHeight + ly - 4,
                name,
                is_sel ? kTextBrass : kTextCream,
                kInkShadow,
                7);
        }
    }

    // Renderizado minimalista pixel art del grafo marítimo, rutas, vista previa y ejércitos.
    {
        const auto& ngraph = app->mil.naval_graph();

        // 0. Capa de depuración del grafo marítimo (tecla G o botón G.MAR)
        if (app->show_naval_graph && ngraph.is_built()) {
            const auto& nodes = ngraph.nodes();
            // Aristas navegables (estrechos destacados en aguamarina brillante)
            for (const auto& n : nodes) {
                int x0 = 0, y0 = 0;
                app->camera.world_to_screen(n.x, n.y, x0, y0);
                for (const auto& e : n.edges) {
                    if (e.to <= n.id || e.to >= nodes.size()) continue;
                    const auto& m = nodes[e.to];
                    int x1 = 0, y1 = 0;
                    app->camera.world_to_screen(m.x, m.y, x1, y1);
                    if (e.is_strait) {
                        set_color(app->renderer, Color{92, 232, 212, 215});
                    } else if (n.is_closed_sea) {
                        set_color(app->renderer, Color{196, 152, 76, 165});
                    } else {
                        set_color(app->renderer, Color{62, 146, 172, 145});
                    }
                    SDL_RenderDrawLine(app->renderer,
                                       ox + x0, oy + kTopBarHeight + y0,
                                       ox + x1, oy + kTopBarHeight + y1);
                }
            }
            // Nodos de zona marítima y puertos (con enlace a costa)
            for (const auto& n : nodes) {
                int sx = 0, sy = 0;
                app->camera.world_to_screen(n.x, n.y, sx, sy);
                const int dx = ox + sx;
                const int dy = oy + kTopBarHeight + sy;
                if (n.kind == engine::military::NavalNodeKind::Port) {
                    int lx = 0, ly = 0;
                    app->camera.world_to_screen(n.land_x, n.land_y, lx, ly);
                    set_color(app->renderer, Color{240, 200, 86, 195});
                    SDL_RenderDrawLine(app->renderer, dx, dy, ox + lx, oy + kTopBarHeight + ly);
                    const SDL_Rect pr{dx - 1, dy - 1, 3, 3};
                    SDL_RenderFillRect(app->renderer, &pr);
                } else {
                    if (n.is_closed_sea) {
                        set_color(app->renderer, Color{226, 168, 72, 220});
                    } else if (n.is_strait) {
                        set_color(app->renderer, Color{112, 244, 224, 235});
                    } else {
                        set_color(app->renderer, Color{102, 196, 222, 185});
                    }
                    const SDL_Rect dr{dx, dy, 2, 2};
                    SDL_RenderFillRect(app->renderer, &dr);
                }
            }
        }

        // 0b. Red vial terrestre, ferrocarriles y puertos provinciales (bajo rutas y ejércitos)
        for (const auto& pa : app->world.provinces) {
            const auto* ia = app->mil.province_infrastructure(pa.id);
            int ax = 0, ay = 0;
            app->camera.world_to_screen(pa.center_x, pa.center_y, ax, ay);
            for (const auto& nb : pa.neighbors) {
                if (nb.province_id <= pa.id || nb.province_id >= app->world.provinces.size()) continue;
                const auto& pb = app->world.provinces[nb.province_id];
                const auto* ib = app->mil.province_infrastructure(pb.id);
                float bx = 0.0f, by = 0.0f;
                const bool has_bp = app->mil.land_hop_crossing_point(pa.id, pb.id, bx, by);
                int cx = 0, cy = 0, sx1 = 0, sy1 = 0;
                app->camera.world_to_screen(pb.center_x, pb.center_y, sx1, sy1);
                const bool rail_a = (ia != nullptr && ia->has_railroad);
                const bool rail_b = (ib != nullptr && ib->has_railroad);
                const bool rail_build = (ia != nullptr && ia->railroad_building) || (ib != nullptr && ib->railroad_building);
                if (rail_a || rail_b) {
                    const bool coal_ok = (rail_a && app->mil.nation_has_coal_for_rail(pa.nation_id)) ||
                                         (rail_b && app->mil.nation_has_coal_for_rail(pb.nation_id));
                    set_color(app->renderer, coal_ok ? Color{156, 206, 224, 155} : Color{198, 108, 86, 140});
                } else if (rail_build) {
                    set_color(app->renderer, Color{208, 174, 96, 125});
                } else {
                    set_color(app->renderer, Color{88, 78, 64, 80});
                }
                if (has_bp) {
                    app->camera.world_to_screen(bx, by, cx, cy);
                    SDL_RenderDrawLine(app->renderer, ox + ax, oy + kTopBarHeight + ay, ox + cx, oy + kTopBarHeight + cy);
                    SDL_RenderDrawLine(app->renderer, ox + cx, oy + kTopBarHeight + cy, ox + sx1, oy + kTopBarHeight + sy1);
                    if (rail_a || rail_b) {
                        const SDL_Rect tie{ox + cx - 1, oy + kTopBarHeight + cy - 1, 3, 3};
                        SDL_RenderFillRect(app->renderer, &tie);
                    }
                } else {
                    SDL_RenderDrawLine(app->renderer, ox + ax, oy + kTopBarHeight + ay, ox + sx1, oy + kTopBarHeight + sy1);
                }
            }
            if (ia != nullptr && (ia->has_harbor || ia->harbor_building)) {
                const SDL_Rect hmark{ox + ax - 6, oy + kTopBarHeight + ay + 5, 4, 4};
                set_color(app->renderer, ia->has_harbor ? Color{88, 198, 228, 235} : Color{228, 176, 84, 220});
                SDL_RenderFillRect(app->renderer, &hmark);
            }
        }

        // 1. Rutas activas (terrestres por centro->frontera->centro; aéreas directas; navales por mar)
        const auto sim_now = app->sim.current_time();
        auto draw_land_or_air_polyline = [&](const engine::military::Army& army,
                                             float start_wx,
                                             float start_wy,
                                             std::uint16_t cur_pid,
                                             const std::vector<std::uint16_t>& hops,
                                             std::size_t start_idx,
                                             Color line_col,
                                             int dash,
                                             int gap) {
            float px_w = start_wx;
            float py_w = start_wy;
            std::uint16_t prev_pid = cur_pid;
            for (std::size_t ri = start_idx; ri < hops.size(); ++ri) {
                const std::uint16_t nxt = hops[ri];
                if (prev_pid >= app->world.provinces.size() || nxt >= app->world.provinces.size()) break;
                const float nx_w = app->world.provinces[nxt].center_x;
                const float ny_w = app->world.provinces[nxt].center_y;
                float bx = 0.0f, by = 0.0f;
                bool use_border = (army.domain == engine::military::UnitDomain::Land) &&
                                  app->mil.land_hop_crossing_point(prev_pid, nxt, bx, by);
                if (use_border && ri == start_idx &&
                    army.state == engine::military::OperationalState::InTransit &&
                    army.move_eta_time > army.move_start_time) {
                    const float vx2 = nx_w - bx;
                    const float vy2 = ny_w - by;
                    const float len2 = std::sqrt(vx2 * vx2 + vy2 * vy2);
                    const float vx1 = bx - app->world.provinces[prev_pid].center_x;
                    const float vy1 = by - app->world.provinces[prev_pid].center_y;
                    const float len1 = std::sqrt(vx1 * vx1 + vy1 * vy1);
                    if (len2 > 1e-3f) {
                        const float dot2 = (px_w - bx) * vx2 + (py_w - by) * vy2;
                        const float err2 = std::abs((px_w - bx) * vy2 - (py_w - by) * vx2) / len2;
                        const float err1 = (len1 > 1e-3f)
                                               ? std::abs((px_w - bx) * vy1 - (py_w - by) * vx1) / len1
                                               : 999.0f;
                        if (dot2 >= 0.0f && err2 <= err1 + 0.05f && err2 < 1.0f) {
                            use_border = false; // Ya cruzó la frontera hacia el centro destino.
                        }
                    }
                }
                if (use_border) {
                    int x0 = 0, y0 = 0, xb = 0, yb = 0, x1 = 0, y1 = 0;
                    app->camera.world_to_screen(px_w, py_w, x0, y0);
                    app->camera.world_to_screen(bx, by, xb, yb);
                    app->camera.world_to_screen(nx_w, ny_w, x1, y1);
                    engine::military::draw_dashed_line(app->renderer, ox + x0, oy + kTopBarHeight + y0,
                                                       ox + xb, oy + kTopBarHeight + yb, line_col, dash, gap);
                    engine::military::draw_dashed_line(app->renderer, ox + xb, oy + kTopBarHeight + yb,
                                                       ox + x1, oy + kTopBarHeight + y1, line_col, dash, gap);
                } else {
                    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
                    app->camera.world_to_screen(px_w, py_w, x0, y0);
                    app->camera.world_to_screen(nx_w, ny_w, x1, y1);
                    engine::military::draw_dashed_line(app->renderer, ox + x0, oy + kTopBarHeight + y0,
                                                       ox + x1, oy + kTopBarHeight + y1, line_col, dash, gap);
                }
                prev_pid = nxt;
                px_w = nx_w;
                py_w = ny_w;
            }
        };

        for (const auto& a : app->mil.armies()) {
            if (!a.is_alive()) continue;
            Color rc{226, 192, 102, 255};
            if (a.owner_nation < app->world.nations.size()) {
                rc = app->world.nations[a.owner_nation].accent_color;
            }
            if (a.domain == engine::military::UnitDomain::Naval) {
                rc = Color{98, 228, 248, 255};
            }
            if (a.forced_march) {
                rc = Color{246, 184, 72, 255};
            }
            if (a.state == engine::military::OperationalState::Retreating) {
                rc = Color{228, 108, 92, 255};
            }

            if (a.domain == engine::military::UnitDomain::Naval) {
                if (a.naval_route.size() < 2U || a.naval_route_index + 1U >= a.naval_route.size()) continue;
                float cur_wx = 0.0f, cur_wy = 0.0f;
                app->mil.army_world_position(a, sim_now, cur_wx, cur_wy);
                for (std::size_t ri = a.naval_route_index + 1U; ri < a.naval_route.size(); ++ri) {
                    const auto* nn = ngraph.node(a.naval_route[ri]);
                    if (nn == nullptr) break;
                    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
                    app->camera.world_to_screen(cur_wx, cur_wy, x0, y0);
                    app->camera.world_to_screen(nn->x, nn->y, x1, y1);
                    engine::military::draw_dashed_line(app->renderer, ox + x0, oy + kTopBarHeight + y0,
                                                       ox + x1, oy + kTopBarHeight + y1, rc, 3, 2);
                    cur_wx = nn->x;
                    cur_wy = nn->y;
                }
                continue;
            }

            if (a.route.empty() || a.route_index >= a.route.size()) continue;
            float cur_wx = 0.0f, cur_wy = 0.0f;
            app->mil.army_world_position(a, sim_now, cur_wx, cur_wy);
            draw_land_or_air_polyline(a, cur_wx, cur_wy, a.location_province, a.route, a.route_index, rc, 3, 2);
        }

        // 2. Vista previa de ruta / alcance al elegir destino (incluye clic sobre agua para flotas)
        if (app->mil_target_mode != MilTargetMode::None &&
            app->selected_army_id != engine::military::kInvalidMilitaryId &&
            app->mouse_ly >= kTopBarHeight && app->mouse_ly < kTopBarHeight + kMapViewHeight) {
            const auto* sa = app->mil.find_army(app->selected_army_id);
            const std::uint16_t dst_pid = app->render_opts.hovered_province;
            int hmx = 0, hmy = 0;
            logical_to_map_coords(*app, app->mouse_lx, app->mouse_ly, hmx, hmy);

            if (sa != nullptr && sa->is_alive()) {
                float sx0_w = 0.0f, sy0_w = 0.0f;
                app->mil.army_world_position(*sa, sim_now, sx0_w, sy0_w);

                if (app->mil_target_mode == MilTargetMode::Move &&
                    sa->domain == engine::military::UnitDomain::Naval) {
                    std::vector<std::uint32_t> npreview;
                    float dist_px = 0.0f;
                    std::int64_t travel_sec = 0;
                    bool ok = false;
                    if (dst_pid != engine::world::kNoProvince && dst_pid < app->world.provinces.size()) {
                        ok = app->mil.find_naval_route_to_province(sa->id, dst_pid, npreview, dist_px, travel_sec).is_ok();
                    } else {
                        ok = app->mil.find_naval_route_to_point(
                                 sa->id, static_cast<float>(hmx), static_cast<float>(hmy), npreview, dist_px, travel_sec)
                                 .is_ok();
                    }
                    const Color pc = ok ? Color{118, 240, 152, 255} : Color{236, 98, 86, 255};
                    if (ok && npreview.size() >= 2U) {
                        for (std::size_t i = 0; i + 1U < npreview.size(); ++i) {
                            const auto* n0 = ngraph.node(npreview[i]);
                            const auto* n1 = ngraph.node(npreview[i + 1U]);
                            if (n0 == nullptr || n1 == nullptr) continue;
                            int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
                            app->camera.world_to_screen(n0->x, n0->y, x0, y0);
                            app->camera.world_to_screen(n1->x, n1->y, x1, y1);
                            engine::military::draw_dashed_line(app->renderer, ox + x0, oy + kTopBarHeight + y0,
                                                               ox + x1, oy + kTopBarHeight + y1, pc, 2, 2);
                        }
                    } else if (dst_pid != engine::world::kNoProvince && dst_pid < app->world.provinces.size()) {
                        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
                        app->camera.world_to_screen(sx0_w, sy0_w, x0, y0);
                        app->camera.world_to_screen(app->world.provinces[dst_pid].center_x,
                                                    app->world.provinces[dst_pid].center_y, x1, y1);
                        engine::military::draw_dashed_line(app->renderer, ox + x0, oy + kTopBarHeight + y0,
                                                           ox + x1, oy + kTopBarHeight + y1, pc, 2, 3);
                    }
                } else if (dst_pid != engine::world::kNoProvince && dst_pid < app->world.provinces.size()) {
                    if (app->mil_target_mode == MilTargetMode::Move) {
                        std::vector<std::uint16_t> preview_route;
                        float dist_px = 0.0f;
                        std::int64_t travel_sec = 0;
                        const bool ok = app->mil.find_route(sa->id, dst_pid, preview_route, dist_px, travel_sec).is_ok();
                        const std::uint8_t dst_nat = app->world.provinces[dst_pid].nation_id;
                        const bool neutral_trespass = ok && sa->domain == engine::military::UnitDomain::Land &&
                                                      !app->mil.are_nations_hostile(sa->owner_nation, dst_nat) &&
                                                      !app->mil.can_nation_transit(sa->owner_nation, dst_nat);
                        const Color pc = !ok ? Color{236, 98, 86, 255}
                                             : (neutral_trespass ? Color{242, 146, 68, 255} : Color{136, 224, 132, 255});
                        if (ok && !preview_route.empty()) {
                            draw_land_or_air_polyline(*sa, sx0_w, sy0_w, sa->location_province, preview_route, 0U, pc, 2, 2);
                        } else {
                            int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
                            app->camera.world_to_screen(sx0_w, sy0_w, x0, y0);
                            app->camera.world_to_screen(app->world.provinces[dst_pid].center_x,
                                                        app->world.provinces[dst_pid].center_y, x1, y1);
                            engine::military::draw_dashed_line(app->renderer, ox + x0, oy + kTopBarHeight + y0,
                                                               ox + x1, oy + kTopBarHeight + y1, pc, 2, 3);
                        }
                    } else {
                        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
                        app->camera.world_to_screen(sx0_w, sy0_w, x0, y0);
                        app->camera.world_to_screen(app->world.provinces[dst_pid].center_x,
                                                    app->world.provinces[dst_pid].center_y, x1, y1);
                        engine::military::draw_dashed_line(app->renderer, ox + x0, oy + kTopBarHeight + y0,
                                                           ox + x1, oy + kTopBarHeight + y1, Color{240, 140, 72, 255}, 3, 2);
                    }
                }
            }
        }

        // 3. Fichas pixel art de ejércitos (interpolación continua en carretera, aire y mar)
        std::vector<int> prov_slot(app->world.provinces.size(), 0);
        std::vector<int> naval_slot(ngraph.nodes().size(), 0);
        for (const auto& a : app->mil.armies()) {
            if (!a.is_alive()) continue;
            float wx = 0.0f, wy = 0.0f;
            app->mil.army_world_position(a, sim_now, wx, wy);
            int slot = 0;
            const bool is_moving = (a.state == engine::military::OperationalState::InTransit ||
                                    a.state == engine::military::OperationalState::Retreating) &&
                                   (a.move_eta_time > a.move_start_time);
            if (a.domain == engine::military::UnitDomain::Naval) {
                if (!is_moving && a.naval_node_id < naval_slot.size()) {
                    slot = naval_slot[a.naval_node_id]++;
                }
            } else {
                if (a.location_province >= app->world.provinces.size()) continue;
                if (!is_moving) {
                    slot = prov_slot[a.location_province]++;
                }
            }
            int sx = 0, sy = 0;
            app->camera.world_to_screen(wx, wy, sx, sy);
            const bool is_nav_icon = (a.domain == engine::military::UnitDomain::Naval);
            const int px = ox + sx - (is_nav_icon ? 5 : 7) + (slot % 3) * 14 - (slot > 0 ? 5 : 0);
            const int py = oy + kTopBarHeight + sy - (is_nav_icon ? 5 : 11) - (slot / 3) * 13;

            Color bg{56, 70, 82, 255};
            if (a.owner_nation < app->world.nations.size()) {
                bg = app->world.nations[a.owner_nation].color;
                bg.r = static_cast<std::uint8_t>(std::max(18, static_cast<int>(bg.r) * 7 / 10));
                bg.g = static_cast<std::uint8_t>(std::max(18, static_cast<int>(bg.g) * 7 / 10));
                bg.b = static_cast<std::uint8_t>(std::max(18, static_cast<int>(bg.b) * 7 / 10));
            }
            const bool is_sel = (a.id == app->selected_army_id);
            const SDL_Rect frame{px - 1, py - 1, 13, 13};
            set_color(app->renderer, is_sel ? Color{248, 224, 128, 255} : (a.forced_march ? Color{246, 172, 64, 255} : kInkShadow));
            SDL_RenderFillRect(app->renderer, &frame);
            const SDL_Rect inner{px, py, 11, 11};
            set_color(app->renderer, bg);
            SDL_RenderFillRect(app->renderer, &inner);

            engine::military::UnitType lead = engine::military::UnitType::Infantry;
            if (!a.units.empty()) lead = a.units[0].type;
            engine::military::draw_unit_icon(app->renderer, lead, px + 1, py + 1, kTextCream, 1);

            const bool carrying = a.is_carrying_troops();
            const bool is_landing = (a.amphibious_state == engine::military::AmphibiousState::Landing ||
                                     a.amphibious_state == engine::military::AmphibiousState::PreparingLanding);
            if (carrying) {
                engine::military::draw_loaded_transport_badge(app->renderer, px, py, is_landing);
            }

            // Indicador de estado (combate / marcha forzada / movimiento / bajo suministro)
            if (a.state == engine::military::OperationalState::InCombat) {
                const SDL_Rect dot{px + 9, py, 3, 3};
                set_color(app->renderer, Color{240, 74, 62, 255});
                SDL_RenderFillRect(app->renderer, &dot);
            } else if (a.forced_march) {
                const SDL_Rect dot{px + 9, py, 3, 3};
                set_color(app->renderer, Color{248, 194, 68, 255});
                SDL_RenderFillRect(app->renderer, &dot);
            } else if (a.state == engine::military::OperationalState::InTransit) {
                const SDL_Rect dot{px + 9, py, 3, 3};
                set_color(app->renderer, Color{108, 212, 240, 255});
                SDL_RenderFillRect(app->renderer, &dot);
            } else if (a.state == engine::military::OperationalState::Retreating ||
                       a.state == engine::military::OperationalState::LowSupply ||
                       is_landing) {
                const SDL_Rect dot{px + 9, py, 3, 3};
                set_color(app->renderer, Color{242, 168, 64, 255});
                SDL_RenderFillRect(app->renderer, &dot);
            }

            // Etiqueta compacta de cantidad total (y carga embarcada si aplica)
            char qbuf[16];
            if (carrying) {
                std::snprintf(qbuf, sizeof(qbuf), "%d+%d", a.total_quantity(), a.embarked_unit_count());
            } else {
                std::snprintf(qbuf, sizeof(qbuf), "%d", a.total_quantity());
            }
            draw_bitmap_text(app->renderer, px + 12, py + 2, qbuf,
                             is_sel ? kTextBrass : (carrying ? Color{118, 224, 128, 255} : kTextCream), 1);
        }
    }

    SDL_RenderSetClipRect(app->renderer, nullptr);

    // 2. Barra superior
    const SDL_Rect top_bar{ox, oy, kLogicalWidth, kTopBarHeight};
    set_color(app->renderer, kBarBg);
    SDL_RenderFillRect(app->renderer, &top_bar);
    set_color(app->renderer, kBarBorder);
    SDL_RenderDrawLine(app->renderer, ox, oy + kTopBarHeight - 1, ox + kLogicalWidth, oy + kTopBarHeight - 1);

    auto draw_btn_offset = [&](const HudButton& b, bool active, Color text_c) {
        const HudButton shifted{b.x + ox, b.y + oy, b.w, b.h, b.label};
        draw_button(app->renderer, shifted, active, kBtnIdle, kBtnActive, kBarBorder, text_c);
    };

    draw_btn_offset(kBtnScenario, app->show_scenario_panel, kTextBrass);

    if (app->mode == engine::geo::WorldGenerationMode::RealWorld) {
        char yr_lbl[12];
        std::snprintf(yr_lbl, sizeof(yr_lbl), "%d", app->real_year);
        const HudButton yr_btn{kBtnRealYear.x, kBtnRealYear.y, kBtnRealYear.w, kBtnRealYear.h, yr_lbl};
        const char* lvl_lbl = "LÄND";
        if (app->real_detail == engine::geo::AdminDetailLevel::Country) lvl_lbl = "PAÍS";
        else if (app->real_detail == engine::geo::AdminDetailLevel::Admin2) lvl_lbl = "KR401";
        else if (app->real_detail == engine::geo::AdminDetailLevel::SubdividedApprox) lvl_lbl = "APRX*";
        const HudButton lv_btn{kBtnRealLevel.x, kBtnRealLevel.y, kBtnRealLevel.w, kBtnRealLevel.h, lvl_lbl};

        draw_btn_offset(yr_btn, false, kTextBrass);
        draw_btn_offset(lv_btn, app->real_detail == engine::geo::AdminDetailLevel::SubdividedApprox, kTextCream);
        draw_btn_offset(kBtnRealBord, app->real_layers.show_regional_borders, kTextCream);
        draw_btn_offset(kBtnRealCities, app->real_layers.show_cities, kTextCream);
        draw_btn_offset(kBtnRealRivers, app->real_layers.show_rivers, kTextCream);
        draw_btn_offset(kBtnRealRes, app->real_layers.show_resources, kTextBrass);
    } else {
        char seed_label[20];
        std::snprintf(seed_label, sizeof(seed_label), "SEM:%llu",
                      static_cast<unsigned long long>(app->current_seed));
        draw_bitmap_text(app->renderer, ox + 65, oy + 8, seed_label, kTextBrass, 1);
        draw_btn_offset(kBtnPrevSeed, false, kTextCream);
        draw_btn_offset(kBtnNextSeed, false, kTextCream);
        draw_btn_offset(kBtnRandom, false, kTextBrass);
        draw_btn_offset(kBtnProvBord, app->render_opts.show_provincial_borders, kTextCream);
        draw_btn_offset(kBtnNatBord, app->render_opts.show_national_borders, kTextCream);
    }

    draw_btn_offset(kBtnLabels, app->show_labels, kTextCream);
    draw_btn_offset(kBtnZoomOut, false, kTextBrass);
    draw_btn_offset(kBtnZoomIn, false, kTextBrass);
    draw_btn_offset(kBtnReset, false, kTextMuted);
    draw_btn_offset(kBtnScale1x, app->display_scale_pref == 1, kTextCream);
    draw_btn_offset(kBtnScale2x, app->display_scale_pref != 1, kTextCream);
    draw_btn_offset(kBtnEconToggle, app->show_econ_panel, kTextBrass);
    draw_btn_offset(kBtnInfoToggle, app->show_info_panel, kTextBrass);
    draw_btn_offset(kBtnSimToggle, app->show_sim_panel, kTextBrass);
    draw_btn_offset(kBtnMilToggle, app->show_mil_panel, kTextBrass);
    draw_btn_offset(kBtnAIToggle, app->show_ai_panel, kTextBrass);

    char top_right[40];
    std::snprintf(top_right, sizeof(top_right), "%s Z:%dX FPS:%u",
                  (app->mode == engine::geo::WorldGenerationMode::RealWorld) ? "REAL" : "PROC",
                  zoom,
                  static_cast<unsigned int>(app->fps));
    draw_bitmap_text(app->renderer, ox + kLogicalWidth - 118, oy + 8, top_right, kTextCream, 1);

    // 2a. Panel flotante de ECONOMÍA Y RECURSOS
    if (app->show_econ_panel && app->selected_nation < app->world.nations.size()) {
        const SDL_Rect panel{ox + kEconPanelX, oy + kEconPanelY, kEconPanelW, kEconPanelH};
        set_color(app->renderer, kBarBg);
        SDL_RenderFillRect(app->renderer, &panel);
        set_color(app->renderer, kBarBorder);
        SDL_RenderDrawRect(app->renderer, &panel);
        SDL_RenderDrawLine(app->renderer, ox + kEconPanelX, oy + kEconPanelY + 15, ox + kEconPanelX + kEconPanelW, oy + kEconPanelY + 15);

        char date_buf[24];
        engine::simulation::format_world_date(app->sim.current_date(), date_buf, sizeof(date_buf), false);
        draw_bitmap_text(app->renderer, ox + kEconPanelX + 6, oy + kEconPanelY + 5, "ECONOMÍA NACIONAL", kTextBrass, 1);
        draw_bitmap_text(app->renderer, ox + kEconPanelX + kEconPanelW - 102, oy + kEconPanelY + 5, date_buf, kTextCream, 1);

        const engine::world::Nation& wn = app->world.nations[app->selected_nation];
        const engine::economy::NationalEconomy* ne = app->econ.nation_economy(app->selected_nation);

        draw_btn_offset(kEconBtnPrevNat, false, kTextCream);
        draw_btn_offset(kEconBtnNextNat, false, kTextCream);
        char nat_label[32];
        std::snprintf(nat_label, sizeof(nat_label), "%.12s(%u)", wn.name.c_str(), static_cast<unsigned int>(wn.provinces.size()));
        draw_bitmap_text(app->renderer, ox + kEconPanelX + 24, oy + kEconPanelY + 23, nat_label, kTextCream, 1, 88);

        draw_btn_offset(kEconBtnTabRes, app->econ_tab == EconTab::Resources, kTextCream);
        draw_btn_offset(kEconBtnTabHist, app->econ_tab == EconTab::History, kTextCream);
        draw_btn_offset(kEconBtnTabDiag, app->econ_tab == EconTab::Diagnostics, kTextCream);
        if (app->mode == engine::geo::WorldGenerationMode::RealWorld) {
            draw_btn_offset(kEconBtnTabScale, app->econ_tab == EconTab::ConversionScale, kTextBrass);
        }

        const bool paused = app->sim.is_paused();
        draw_btn_offset(paused ? kEconBtnPlay : kEconBtnPause, !paused, paused ? kTextBrass : kTextCream);
        const HudButton speed_btn{
            kEconBtnSpeed.x, kEconBtnSpeed.y, kEconBtnSpeed.w, kEconBtnSpeed.h,
            kSpeedPresets[app->speed_preset_index].label
        };
        draw_btn_offset(speed_btn, false, kTextCream);
        draw_btn_offset(kEconBtnStep1D, false, kTextCream);
        draw_btn_offset(kEconBtnStep5D, false, kTextCream);
        draw_btn_offset(kEconBtnStep30D, false, kTextBrass);
        draw_btn_offset(kEconBtnReset, false, kTextMuted);

        SDL_RenderDrawLine(app->renderer, ox + kEconPanelX + 4, oy + kEconPanelY + 55, ox + kEconPanelX + kEconPanelW - 4, oy + kEconPanelY + 55);

        if (ne != nullptr && app->econ_tab == EconTab::Resources) {
            draw_bitmap_text(app->renderer, ox + kEconPanelX + 6, oy + kEconPanelY + 60,
                             "RECURSO   RESERVA  PROD  CONS   NETO", kTextBrass, 1);
            for (std::size_t r = 0; r < engine::economy::kResourceCount; ++r) {
                const auto rid = static_cast<engine::economy::ResourceId>(r);
                const auto& lg = ne->resources[r];
                const int ry = oy + kEconPanelY + 74 + static_cast<int>(r) * 12;
                char stock_buf[16], prod_buf[16], cons_buf[16], net_buf[16];
                std::snprintf(stock_buf, sizeof(stock_buf), "%7lld", static_cast<long long>(lg.stock));
                std::snprintf(prod_buf, sizeof(prod_buf), "%5lld", static_cast<long long>(lg.production));
                std::snprintf(cons_buf, sizeof(cons_buf), "%5lld", static_cast<long long>(lg.consumption));
                std::snprintf(net_buf, sizeof(net_buf), "%+6lld", static_cast<long long>(lg.net_variation));
                const Color row_color = (lg.last_deficit > 0) ? kTextWarn
                    : (lg.net_variation > 0 ? kTextGood : (lg.net_variation < 0 ? kTextBrass : kTextCream));
                draw_bitmap_text(app->renderer, ox + kEconPanelX + 6, ry, engine::economy::resource_name_es(rid), kTextCream, 1);
                draw_bitmap_text(app->renderer, ox + kEconPanelX + 66, ry, stock_buf, row_color, 1);
                draw_bitmap_text(app->renderer, ox + kEconPanelX + 114, ry, prod_buf, row_color, 1);
                draw_bitmap_text(app->renderer, ox + kEconPanelX + 150, ry, cons_buf, row_color, 1);
                draw_bitmap_text(app->renderer, ox + kEconPanelX + 186, ry, net_buf, row_color, 1);
            }
            SDL_RenderDrawLine(app->renderer, ox + kEconPanelX + 4, oy + kEconPanelY + 148, ox + kEconPanelX + kEconPanelW - 4, oy + kEconPanelY + 148);
            char fiscal_line[64];
            std::snprintf(fiscal_line, sizeof(fiscal_line), "ING:+%lld GAS:-%lld BAL:%+lld$",
                          static_cast<long long>(ne->income), static_cast<long long>(ne->expenses), static_cast<long long>(ne->balance));
            draw_bitmap_text(app->renderer, ox + kEconPanelX + 6, oy + kEconPanelY + 154, fiscal_line, (ne->balance >= 0) ? kTextGood : kTextWarn, 1);
            draw_bitmap_text(app->renderer, ox + kEconPanelX + 6, oy + kEconPanelY + 168,
                             ne->any_shortage ? "¡ESCASEZ ACTIVA!" : "ESTADO: ESTABLE",
                             ne->any_shortage ? kTextWarn : kTextMuted, 1);
        } else if (ne != nullptr && app->econ_tab == EconTab::History) {
            draw_bitmap_text(app->renderer, ox + kEconPanelX + 6, oy + kEconPanelY + 60, "HISTORIAL DE CICLOS:", kTextBrass, 1);
            if (ne->history_count == 0U) {
                draw_bitmap_text(app->renderer, ox + kEconPanelX + 6, oy + kEconPanelY + 78, "AVANZA +1D O +5D PARA REGISTRAR.", kTextMuted, 1);
            } else {
                const std::size_t rows = std::min<std::size_t>(ne->history_count, 8U);
                for (std::size_t i = 0; i < rows; ++i) {
                    const auto* h = ne->history_at(i);
                    if (h == nullptr) continue;
                    char line[64];
                    std::snprintf(line, sizeof(line), "C#%03llu BAL:%+4lld ALI:%+4lld %s",
                                  static_cast<unsigned long long>(h->cycle_number),
                                  static_cast<long long>(h->balance),
                                  static_cast<long long>(h->net[0]),
                                  h->had_shortage ? "ESC!" : "OK");
                    draw_bitmap_text(app->renderer, ox + kEconPanelX + 6, oy + kEconPanelY + 74 + static_cast<int>(i) * 12,
                                     line, h->had_shortage ? kTextWarn : kTextCream, 1);
                }
            }
        } else if (app->econ_tab == EconTab::Diagnostics) {
            const auto& d = app->econ.diagnostics();
            char d1[64], d2[64], d3[64];
            std::snprintf(d1, sizeof(d1), "CICLOS:%llu  TX:%llu", static_cast<unsigned long long>(d.cycles_processed), static_cast<unsigned long long>(d.transactions_recorded));
            std::snprintf(d2, sizeof(d2), "DUP:%llu DESB:%llu ERR:%llu", static_cast<unsigned long long>(d.duplicates_blocked), static_cast<unsigned long long>(d.overflows_blocked), static_cast<unsigned long long>(d.validation_errors));
            std::snprintf(d3, sizeof(d3), "ESCASECES:%llu  VERIF:%08X", static_cast<unsigned long long>(d.shortage_events), static_cast<unsigned int>(d.economy_checksum & 0xFFFFFFFFULL));
            draw_bitmap_text(app->renderer, ox + kEconPanelX + 6, oy + kEconPanelY + 62, "DIAGNÓSTICO ECONÓMICO:", kTextBrass, 1);
            draw_bitmap_text(app->renderer, ox + kEconPanelX + 6, oy + kEconPanelY + 78, d1, kTextCream, 1);
            draw_bitmap_text(app->renderer, ox + kEconPanelX + 6, oy + kEconPanelY + 94, d2, kTextCream, 1);
            draw_bitmap_text(app->renderer, ox + kEconPanelX + 6, oy + kEconPanelY + 110, d3, (d.shortage_events > 0) ? kTextWarn : kTextGood, 1);
        } else if (app->econ_tab == EconTab::ConversionScale && app->mode == engine::geo::WorldGenerationMode::RealWorld) {
            draw_bitmap_text(app->renderer, ox + kEconPanelX + 6, oy + kEconPanelY + 60,
                             "REGLAS DE ESCALA REAL -> JUEGO:", kTextBrass, 1);

            char v1[16], v2[16], v3[16], v4[16];
            std::snprintf(v1, sizeof(v1), "%d%%", static_cast<int>(app->econ_scale.global_output_scale_pct));
            std::snprintf(v2, sizeof(v2), "%.1fM", static_cast<double>(app->econ_scale.pop_per_food_consumption) / 1000000.0);
            std::snprintf(v3, sizeof(v3), "%lldK", static_cast<long long>(app->econ_scale.gdp_mio_per_tax_unit / 1000LL));
            std::snprintf(v4, sizeof(v4), "+%d%%", static_cast<int>(app->econ_scale.active_deposit_bonus_pct));

            draw_bitmap_text(app->renderer, ox + kEconPanelX + 6, oy + kEconPanelY + 75,  "ESCALA GLOBAL", kTextCream, 1);
            draw_bitmap_text(app->renderer, ox + kEconPanelX + 199, oy + kEconPanelY + 75, v1, kTextBrass, 1);
            draw_bitmap_text(app->renderer, ox + kEconPanelX + 6, oy + kEconPanelY + 93,  "HAB / CONSUMO ALI.", kTextCream, 1);
            draw_bitmap_text(app->renderer, ox + kEconPanelX + 199, oy + kEconPanelY + 93, v2, kTextBrass, 1);
            draw_bitmap_text(app->renderer, ox + kEconPanelX + 6, oy + kEconPanelY + 111, "M€ PIB / IMPUESTO", kTextCream, 1);
            draw_bitmap_text(app->renderer, ox + kEconPanelX + 199, oy + kEconPanelY + 111, v3, kTextBrass, 1);
            draw_bitmap_text(app->renderer, ox + kEconPanelX + 6, oy + kEconPanelY + 129, "BONO MINA ACTIVA", kTextCream, 1);
            draw_bitmap_text(app->renderer, ox + kEconPanelX + 199, oy + kEconPanelY + 129, v4, kTextBrass, 1);

            draw_btn_offset(kScaleOutMinus, false, kTextCream);
            draw_btn_offset(kScaleOutPlus, false, kTextCream);
            draw_btn_offset(kScalePopMinus, false, kTextCream);
            draw_btn_offset(kScalePopPlus, false, kTextCream);
            draw_btn_offset(kScaleGdpMinus, false, kTextCream);
            draw_btn_offset(kScaleGdpPlus, false, kTextCream);
            draw_btn_offset(kScaleMineMinus, false, kTextCream);
            draw_btn_offset(kScaleMinePlus, false, kTextCream);
            draw_btn_offset(kScaleApplyBtn, true, kTextCream);
            draw_bitmap_text(app->renderer, ox + kEconPanelX + 6, oy + kEconPanelY + 174,
                             "NO ALTERA LOS DATOS HISTÓRICOS.", kTextMuted, 1);
        }
    }

    // 2b. Panel técnico flotante de SIMULACIÓN
    if (app->show_sim_panel) {
        const SDL_Rect panel{ox + kSimPanelX, oy + kSimPanelY, kSimPanelW, kSimPanelH};
        set_color(app->renderer, kBarBg);
        SDL_RenderFillRect(app->renderer, &panel);
        set_color(app->renderer, kBarBorder);
        SDL_RenderDrawRect(app->renderer, &panel);
        SDL_RenderDrawLine(app->renderer, ox + kSimPanelX, oy + kSimPanelY + 15, ox + kSimPanelX + kSimPanelW, oy + kSimPanelY + 15);
        draw_bitmap_text(app->renderer, ox + kSimPanelX + 6, oy + kSimPanelY + 5, "SIMULACIÓN", kTextBrass, 1);
        const bool paused = app->sim.is_paused();
        draw_bitmap_text(app->renderer, ox + kSimPanelX + kSimPanelW - 44, oy + kSimPanelY + 5,
                         paused ? " PAUSA" : "ACTIVO", paused ? kTextMuted : kTextBrass, 1);
        char date_buf[32], date_line[48];
        engine::simulation::format_world_date(app->sim.current_date(), date_buf, sizeof(date_buf), false);
        std::snprintf(date_line, sizeof(date_line), "FECHA: %s", date_buf);
        draw_bitmap_text(app->renderer, ox + kSimPanelX + 6, oy + kSimPanelY + 21, date_line, kTextCream, 1);
        draw_btn_offset(paused ? kSimBtnPlay : kSimBtnPause, !paused, paused ? kTextBrass : kTextCream);
        const HudButton speed_btn{kSimBtnSpeed.x, kSimBtnSpeed.y, kSimBtnSpeed.w, kSimBtnSpeed.h, kSpeedPresets[app->speed_preset_index].label};
        draw_btn_offset(speed_btn, false, kTextCream);
        draw_btn_offset(kSimBtnStepH, false, kTextCream);
        draw_btn_offset(kSimBtnStepD, false, kTextCream);
        draw_btn_offset(kSimBtnAddEv, false, kTextBrass);
        draw_btn_offset(kSimBtnReset, false, kTextMuted);
        char stats_line[48];
        std::snprintf(stats_line, sizeof(stats_line), "PROC:%llu PEND:%zu",
                      static_cast<unsigned long long>(app->sim.events_processed()), app->sim.pending_event_count());
        draw_bitmap_text(app->renderer, ox + kSimPanelX + 6, oy + kSimPanelY + 54, stats_line, kTextMuted, 1);
    }

    // 2c. Panel Inspector Regional / Recursos / Fuentes
    render_info_panel(*app, ox, oy);

    // 2c2. Panel Militar temporal (EJÉR / RECL / BAT / TERR)
    if (app->show_mil_panel) {
        const SDL_Rect mp{ox + kMilPanelX, oy + kMilPanelY, kMilPanelW, kMilPanelH};
        set_color(app->renderer, kBarBg);
        SDL_RenderFillRect(app->renderer, &mp);
        set_color(app->renderer, kBarBorder);
        SDL_RenderDrawRect(app->renderer, &mp);
        SDL_RenderDrawLine(app->renderer, ox + kMilPanelX, oy + kMilPanelY + 15, ox + kMilPanelX + kMilPanelW, oy + kMilPanelY + 15);

        const char* mode_lbl = "ACTIVO";
        Color mode_col = kTextGood;
        if (app->mil_target_mode == MilTargetMode::Move) { mode_lbl = "ELIGE DEST."; mode_col = kTextBrass; }
        else if (app->mil_target_mode == MilTargetMode::RangedAttack) { mode_lbl = "ELIGE BLANC."; mode_col = kTextWarn; }
        draw_bitmap_text(app->renderer, ox + kMilPanelX + 6, oy + kMilPanelY + 5, "SISTEMA MILITAR", kTextBrass, 1);
        draw_bitmap_text(app->renderer, ox + kMilPanelX + kMilPanelW - 82, oy + kMilPanelY + 5, mode_lbl, mode_col, 1, 78);

        draw_btn_offset(kMilBtnTabArmy, app->mil_tab == MilTab::Armies, kTextCream);
        draw_btn_offset(kMilBtnTabRec, app->mil_tab == MilTab::Recruit, kTextCream);
        draw_btn_offset(kMilBtnTabAnf, app->mil_tab == MilTab::Amphibious, kTextCream);
        draw_btn_offset(kMilBtnTabBat, app->mil_tab == MilTab::Battles, kTextCream);
        draw_btn_offset(kMilBtnTabTerr, app->mil_tab == MilTab::Terrain, kTextCream);
        draw_btn_offset(kMilBtnStep1H, false, kTextCream);
        draw_btn_offset(kMilBtnStep1D, false, kTextCream);
        draw_btn_offset(kMilBtnStep5D, false, kTextBrass);

        SDL_RenderDrawLine(app->renderer, ox + kMilPanelX + 4, oy + kMilPanelY + 34, ox + kMilPanelX + kMilPanelW - 4, oy + kMilPanelY + 34);
        const int tx = ox + kMilPanelX + 6;
        const int maxw = kMilPanelW - 12;

        if (app->mil_tab == MilTab::Armies) {
            draw_btn_offset(kMilBtnPrevArmy, false, kTextCream);
            draw_btn_offset(kMilBtnNextArmy, false, kTextCream);
            const auto* sa = app->mil.find_army(app->selected_army_id);
            if (sa == nullptr || !sa->is_alive()) {
                draw_bitmap_text(app->renderer, tx + 22, oy + kMilPanelY + 40, "SIN EJÉRCITO SELECCIONADO", kTextMuted, 1, 224);
            } else {
                const char* nat_name = (sa->owner_nation < app->world.nations.size())
                                           ? app->world.nations[sa->owner_nation].name.c_str()
                                           : "?";
                const char* prov_name = (sa->location_province < app->world.provinces.size())
                                            ? app->world.provinces[sa->location_province].name.c_str()
                                            : ((sa->domain == engine::military::UnitDomain::Naval) ? "ALTA MAR" : "?");
                char hdr[96];
                std::snprintf(hdr, sizeof(hdr), "#%u %s", sa->id, sa->name.c_str());
                draw_bitmap_text(app->renderer, tx + 22, oy + kMilPanelY + 40, hdr, kTextBrass, 1, 224);

                char l1[96], l2[96], l3[96], l4[96];
                std::snprintf(l1, sizeof(l1), "NAC: %.16s | DOM: %s", nat_name, engine::military::domain_name_es(sa->domain));
                std::snprintf(l2, sizeof(l2), "UBIC: %.18s | EST: %s", prov_name, engine::military::operational_state_es(sa->state));
                const int mhp = std::max<int>(1, sa->max_hp_total(app->mil.config()));
                std::snprintf(l3, sizeof(l3), "SALUD:%d/%d MOR:%d ORG:%d SUM:%d%%",
                              sa->total_hp(), mhp, sa->morale, sa->organization, sa->supply_pct);
                const auto sb = app->mil.evaluate_army_strength(sa->id, true);
                const std::int32_t eff_spd = app->mil.effective_army_speed_px_h(sa->id);
                std::snprintf(l4, sizeof(l4), "ATQ:%d DEF:%d VEL:%d (%d) ALC:%d",
                              sb.effective_attack, sb.effective_defense, eff_spd,
                              sb.slowest_speed_px_h, sb.max_range_hops);

                draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 56, l1, kTextCream, 1, maxw);
                draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 68, l2, kTextCream, 1, maxw);
                draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 80, l3,
                                 (sa->morale < 35 || sa->supply_pct < 60) ? kTextWarn : kTextGood, 1, maxw);
                draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 92, l4,
                                 sa->forced_march ? Color{246, 184, 72, 255} : kTextBrass, 1, maxw);

                if (sa->isolated) {
                    draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 104, "AVISO: FUERZA AISLADA (-18% EFIC.)", kTextWarn, 1, maxw);
                } else if (sa->forced_march) {
                    draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 104, "MARCHA FORZADA: +50% VEL / -5%HP HORA", Color{246, 184, 72, 255}, 1, maxw);
                } else if (sa->domain == engine::military::UnitDomain::Naval &&
                           sa->transport_capacity_total(app->mil.config()) > 0) {
                    char cv[96];
                    std::snprintf(cv, sizeof(cv), "CAP.TRANSP: %d/%d | %s",
                                  sa->cargo_used(app->mil.config()),
                                  sa->transport_capacity_total(app->mil.config()),
                                  engine::military::amphibious_state_es(sa->amphibious_state));
                    draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 104, cv,
                                     sa->is_carrying_troops() ? Color{118, 224, 128, 255} : kTextMuted, 1, maxw);
                } else if (sa->domain == engine::military::UnitDomain::Naval && sa->naval_route.size() >= 2U) {
                    const std::size_t rem = (sa->naval_route_index + 1U < sa->naval_route.size())
                                                ? (sa->naval_route.size() - sa->naval_route_index - 1U)
                                                : 0U;
                    const char* dst_lbl = (sa->destination_province < app->world.provinces.size())
                                              ? app->world.provinces[sa->destination_province].name.c_str()
                                              : "ALTA MAR";
                    char mv[96];
                    std::snprintf(mv, sizeof(mv), "MAR -> %.18s (%zu NOD.)", dst_lbl, rem);
                    draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 104, mv, Color{108, 212, 240, 255}, 1, maxw);
                } else if (sa->destination_province < app->world.provinces.size()) {
                    char mv[96];
                    std::snprintf(mv, sizeof(mv), "RUTA -> %.20s (%zu SALT.)",
                                  app->world.provinces[sa->destination_province].name.c_str(),
                                  sa->route.size() - sa->route_index);
                    draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 104, mv, Color{108, 212, 240, 255}, 1, maxw);
                } else {
                    draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 104, "COMPOSICIÓN DEL EJÉRCITO:", kTextMuted, 1, maxw);
                }

                for (std::size_t ui = 0; ui < sa->units.size() && ui < 5U; ++ui) {
                    const auto& g = sa->units[ui];
                    const auto& ud = engine::military::unit_def(app->mil.config(), g.type);
                    const int uy = oy + kMilPanelY + 118 + static_cast<int>(ui) * 13;
                    engine::military::draw_unit_icon(app->renderer, g.type, tx, uy - 1, kTextBrass, 1);
                    char uline[96];
                    std::snprintf(uline, sizeof(uline), "%s x%d (HP:%d A:%d D:%d)",
                                  ud.name_es, g.quantity, g.hp_total, ud.attack * g.quantity, ud.defense * g.quantity);
                    draw_bitmap_text(app->renderer, tx + 11, uy, uline, kTextCream, 1, maxw - 12);
                }

                draw_btn_offset(kMilBtnMoveMode, app->mil_target_mode == MilTargetMode::Move, kTextBrass);
                draw_btn_offset(kMilBtnAtkMode, app->mil_target_mode == MilTargetMode::RangedAttack, kTextWarn);
                draw_btn_offset(kMilBtnCancel, false, kTextCream);
                draw_btn_offset(kMilBtnRetreat, false, kTextWarn);
                draw_btn_offset(kMilBtnSplit, false, kTextCream);
                draw_btn_offset(kMilBtnMerge, false, kTextCream);
                draw_btn_offset(kMilBtnForceMarch, sa->forced_march, sa->forced_march ? Color{246, 184, 72, 255} : kTextCream);
                draw_btn_offset(kMilBtnDestroy, false, kTextWarn);
            }
        } else if (app->mil_tab == MilTab::Recruit) {
            draw_btn_offset(kMilBtnUnitPrev, false, kTextCream);
            draw_btn_offset(kMilBtnUnitNext, false, kTextCream);
            const auto ut = static_cast<engine::military::UnitType>(app->recruit_unit_index);
            const auto& ud = engine::military::unit_def(app->mil.config(), ut);
            char uh[64];
            std::snprintf(uh, sizeof(uh), "%s (%s)", ud.name_es, engine::military::domain_name_es(ud.domain));
            draw_bitmap_text(app->renderer, tx + 24, oy + kMilPanelY + 41, uh, kTextBrass, 1, 222);

            engine::military::draw_unit_icon(app->renderer, ut, tx, oy + kMilPanelY + 58, kTextCream, 2);
            char st1[96], st2[96];
            std::snprintf(st1, sizeof(st1), "HP:%d ATQ:%d DEF:%d VEL:%d", ud.max_hp, ud.attack, ud.defense, ud.speed_px_per_hour);
            std::snprintf(st2, sizeof(st2), "ALC:%u PROD:%dh %s",
                          static_cast<unsigned>(ud.range_hops),
                          ud.production_time_seconds / 3600,
                          ud.requires_coast ? "[COSTA]" : "");
            draw_bitmap_text(app->renderer, tx + 22, oy + kMilPanelY + 58, st1, kTextCream, 1, maxw - 22);
            draw_bitmap_text(app->renderer, tx + 22, oy + kMilPanelY + 70, st2, ud.requires_coast ? Color{108, 212, 240, 255} : kTextMuted, 1, maxw - 22);

            {
                const std::string desc_str(ud.description_es);
                const std::size_t max_chars = 42U;
                if (desc_str.size() <= max_chars) {
                    draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 84, ud.description_es, kTextMuted, 1, maxw);
                } else {
                    std::size_t cut = desc_str.rfind(' ', max_chars);
                    if (cut == std::string::npos || cut < 18U) cut = max_chars;
                    const std::string l_a = desc_str.substr(0, cut);
                    const std::string l_b = desc_str.substr(cut + (desc_str[cut] == ' ' ? 1U : 0U));
                    draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 82, l_a.c_str(), kTextMuted, 1, maxw);
                    draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 92, l_b.c_str(), kTextMuted, 1, maxw);
                }
            }

            const auto cost = app->mil.calculate_unit_cost(ut, app->recruit_qty);
            char c1[96], c2[96], m1[96];
            std::snprintf(c1, sizeof(c1), "COSTE x%d: ALI:%lld MAD:%lld HIE:%lld",
                          app->recruit_qty,
                          static_cast<long long>(cost[0]),
                          static_cast<long long>(cost[1]),
                          static_cast<long long>(cost[2]));
            std::snprintf(c2, sizeof(c2), "CAR:%lld PET:%lld DIN:%lld$",
                          static_cast<long long>(cost[3]),
                          static_cast<long long>(cost[4]),
                          static_cast<long long>(cost[5]));
            std::snprintf(m1, sizeof(m1), "MANT/DÍA u.: A:%lld C:%lld P:%lld D:%lld$",
                          static_cast<long long>(ud.upkeep_per_cycle[0]),
                          static_cast<long long>(ud.upkeep_per_cycle[3]),
                          static_cast<long long>(ud.upkeep_per_cycle[4]),
                          static_cast<long long>(ud.upkeep_per_cycle[5]));
            draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 106, c1, kTextCream, 1, maxw);
            draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 118, c2, kTextCream, 1, maxw);
            draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 132, m1, kTextBrass, 1, maxw);

            const std::uint16_t pid = app->render_opts.selected_province;
            if (pid < app->world.provinces.size()) {
                const auto& pr = app->world.provinces[pid];
                const bool afford = app->mil.can_afford_units(pr.nation_id, ut, app->recruit_qty);
                char pl[96];
                std::snprintf(pl, sizeof(pl), "DEST: %.22s (%s)", pr.name.c_str(), pr.is_coastal ? "COSTA" : "INT.");
                draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 148, pl, kTextCream, 1, maxw);
                draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 162,
                                 afford ? "FONDOS SUFICIENTES" : "FONDOS INSUFICIENTES",
                                 afford ? kTextGood : kTextWarn, 1, maxw);
            } else {
                draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 150, "SELECCIONA UNA PROVINCIA EN EL MAPA", kTextWarn, 1, maxw);
            }

            char ord_info[64];
            std::snprintf(ord_info, sizeof(ord_info), "ÓRDENES EN CURSO: %zu", app->mil.production_orders().size());
            draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 176, ord_info, kTextMuted, 1, maxw);

            draw_btn_offset(kMilBtnQty1, app->recruit_qty == 1, kTextCream);
            draw_btn_offset(kMilBtnQty5, app->recruit_qty == 5, kTextCream);
            draw_btn_offset(kMilBtnRecruit, true, kTextCream);
        } else if (app->mil_tab == MilTab::Amphibious) {
            draw_btn_offset(kMilBtnPrevArmy, false, kTextCream);
            draw_btn_offset(kMilBtnNextArmy, false, kTextCream);
            const auto* sa = app->mil.find_army(app->selected_army_id);
            if (sa == nullptr || !sa->is_alive()) {
                draw_bitmap_text(app->renderer, tx + 22, oy + kMilPanelY + 40, "SELECCIONA UNA FLOTA O EJÉRCITO", kTextMuted, 1, 224);
            } else {
                const bool is_nav = (sa->domain == engine::military::UnitDomain::Naval);
                const char* prov_name = (sa->location_province < app->world.provinces.size())
                                            ? app->world.provinces[sa->location_province].name.c_str()
                                            : (is_nav ? "ALTA MAR" : "?");
                const bool coastal = (sa->location_province < app->world.provinces.size()) &&
                                     app->world.provinces[sa->location_province].is_coastal;
                const char* zone_tag = coastal ? "PUERTO" : (is_nav ? "MAR" : "INT.");
                char hdr[96];
                std::snprintf(hdr, sizeof(hdr), "#%u %s", sa->id, sa->name.c_str());
                draw_bitmap_text(app->renderer, tx + 22, oy + kMilPanelY + 40, hdr, kTextBrass, 1, 224);

                char l1[96], l2[96];
                std::snprintf(l1, sizeof(l1), "UBIC: %.16s [%s]", prov_name, zone_tag);
                if (app->show_naval_graph) {
                    const auto& ns = app->mil.naval_graph().stats();
                    std::snprintf(l2, sizeof(l2), "G.MAR:%uN %uP %uE %uEST",
                                  ns.sea_nodes, ns.port_nodes, ns.total_edges, ns.strait_edges);
                } else {
                    std::snprintf(l2, sizeof(l2), "ANF: %s", engine::military::amphibious_state_es(sa->amphibious_state));
                }
                draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 56, l1, (coastal || is_nav) ? kTextGood : kTextWarn, 1, maxw);
                draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 68, l2,
                                 app->show_naval_graph ? Color{98, 228, 248, 255}
                                                       : (sa->amphibious_state == engine::military::AmphibiousState::Landing ? kTextWarn : kTextCream),
                                 1, maxw);

                if (is_nav) {
                    const int cap_tot = sa->transport_capacity_total(app->mil.config());
                    const int cap_use = sa->cargo_used(app->mil.config());
                    char cp[96];
                    std::snprintf(cp, sizeof(cp), "CAPACIDAD: %d / %d  (LIBRE: %d)", cap_use, cap_tot, std::max(0, cap_tot - cap_use));
                    draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 82, cp,
                                     cap_tot > 0 ? Color{118, 224, 128, 255} : kTextWarn, 1, maxw);
                    // Barra visual de capacidad de carga
                    const SDL_Rect bar_bg{tx, oy + kMilPanelY + 94, maxw, 6};
                    set_color(app->renderer, kInkShadow);
                    SDL_RenderFillRect(app->renderer, &bar_bg);
                    if (cap_tot > 0 && cap_use > 0) {
                        const int fw = std::min(maxw, (cap_use * maxw) / cap_tot);
                        const SDL_Rect bar_fg{tx, oy + kMilPanelY + 94, fw, 6};
                        set_color(app->renderer, cap_use >= cap_tot ? kTextWarn : Color{118, 224, 128, 255});
                        SDL_RenderFillRect(app->renderer, &bar_fg);
                    }
                    if (sa->naval_route.size() >= 2U) {
                        const std::size_t rem = (sa->naval_route_index + 1U < sa->naval_route.size())
                                                    ? (sa->naval_route.size() - sa->naval_route_index - 1U)
                                                    : 0U;
                        const char* dst_lbl = (sa->destination_province < app->world.provinces.size())
                                                  ? app->world.provinces[sa->destination_province].name.c_str()
                                                  : "ALTA MAR";
                        char rt[96];
                        std::snprintf(rt, sizeof(rt), "RUMBO -> %.15s (%zu NOD.)", dst_lbl, rem);
                        draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 104, rt, Color{108, 212, 240, 255}, 1, maxw);
                    } else if (sa->destination_province < app->world.provinces.size()) {
                        char rt[96];
                        std::snprintf(rt, sizeof(rt), "RUMBO -> %.22s",
                                      app->world.provinces[sa->destination_province].name.c_str());
                        draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 104, rt, Color{108, 212, 240, 255}, 1, maxw);
                    } else if (const auto* op = app->mil.find_amphibious_op_for_army(sa->id)) {
                        const std::int64_t rem_s = std::max<std::int64_t>(0, op->eta_time - app->sim.current_time());
                        char et[96];
                        std::snprintf(et, sizeof(et), "OP. %s (ETA: %.1f h)",
                                      op->is_disembark ? (op->hostile_landing ? "ASALTO" : "DESEMB.") : "EMBARQ.",
                                      static_cast<double>(rem_s) / 3600.0);
                        draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 104, et, kTextWarn, 1, maxw);
                    } else {
                        draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 104, "TROPAS EMBARCADAS:", kTextMuted, 1, maxw);
                    }

                    int cy = oy + kMilPanelY + 118;
                    if (sa->embarked_forces.empty()) {
                        draw_bitmap_text(app->renderer, tx, cy, "BUQUE VACÍO (SIN TROPAS A BORDO)", kTextMuted, 1, maxw);
                    } else {
                        for (const auto& ef : sa->embarked_forces) {
                            char fl[96];
                            std::snprintf(fl, sizeof(fl), "F.#%u MOR:%d EXP:%d", ef.army_id, ef.morale, ef.experience);
                            draw_bitmap_text(app->renderer, tx, cy, fl, kTextBrass, 1, maxw);
                            cy += 11;
                            for (std::size_t ui = 0; ui < ef.units.size() && cy < oy + kMilPanelY + 180; ++ui) {
                                const auto& g = ef.units[ui];
                                const auto& ud = engine::military::unit_def(app->mil.config(), g.type);
                                engine::military::draw_unit_icon(app->renderer, g.type, tx, cy - 1, Color{118, 224, 128, 255}, 1);
                                char ul[96];
                                std::snprintf(ul, sizeof(ul), "%s x%d (HP:%d PESO:%d)",
                                              ud.name_es, g.quantity, g.hp_total, g.quantity * ud.cargo_weight);
                                draw_bitmap_text(app->renderer, tx + 11, cy, ul, kTextCream, 1, maxw - 12);
                                cy += 12;
                            }
                        }
                    }
                } else {
                    const std::uint32_t tfid = app->mil.find_available_transport_in_province(sa->owner_nation, sa->location_province);
                    std::int32_t wt = 0;
                    for (const auto& g : sa->units) {
                        wt += g.quantity * engine::military::unit_def(app->mil.config(), g.type).cargo_weight;
                    }
                    char wl[96];
                    std::snprintf(wl, sizeof(wl), "PESO EMBARQUE TOTAL: %d", wt);
                    draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 86, wl, kTextBrass, 1, maxw);
                    if (tfid != engine::military::kInvalidMilitaryId) {
                        const auto* tf = app->mil.find_army(tfid);
                        char tl[96];
                        std::snprintf(tl, sizeof(tl), "FLOTA DISP.: #%u (%d/%d)",
                                      tfid,
                                      tf ? tf->cargo_used(app->mil.config()) : 0,
                                      tf ? tf->transport_capacity_total(app->mil.config()) : 0);
                        draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 102, tl, Color{118, 224, 128, 255}, 1, maxw);
                    } else {
                        draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 102, "SIN TRANSPORTE EN ESTA COSTA", kTextWarn, 1, maxw);
                    }
                    draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 122, "USA EMB.TOD / EMB.1 PARA CARGAR.", kTextMuted, 1, maxw);
                    draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 136, "USA SIG.FLOTA PARA VER TRANSPORTES.", kTextMuted, 1, maxw);
                }
            }
            draw_btn_offset(kMilBtnEmbAll, false, Color{118, 224, 128, 255});
            draw_btn_offset(kMilBtnEmbOne, false, kTextCream);
            draw_btn_offset(kMilBtnDisAll, false, kTextBrass);
            draw_btn_offset(kMilBtnDisOne, false, kTextCream);
            draw_btn_offset(kMilBtnAnfMove, app->mil_target_mode == MilTargetMode::Move, Color{108, 212, 240, 255});
            draw_btn_offset(kMilBtnAnfCanc, false, kTextWarn);
            draw_btn_offset(kMilBtnAnfFleet, false, kTextCream);
            draw_btn_offset(kMilBtnNavGraph, app->show_naval_graph, Color{98, 228, 248, 255});
        } else if (app->mil_tab == MilTab::Battles) {
            draw_btn_offset(kMilBtnLogPrev, false, kTextCream);
            draw_btn_offset(kMilBtnLogNext, false, kTextCream);
            char hdr[64];
            std::snprintf(hdr, sizeof(hdr), "ACTIVAS:%zu | INFORMES:%zu",
                          app->mil.active_battles().size(), app->mil.battle_report_count());
            draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 40, hdr, kTextBrass, 1, 210);

            int ry = oy + kMilPanelY + 56;
            for (std::size_t i = 0; i < app->mil.active_battles().size() && i < 2U; ++i) {
                const auto& b = app->mil.active_battles()[i];
                const char* pn = (b.province_id < app->world.provinces.size()) ? app->world.provinces[b.province_id].name.c_str() : "?";
                char bl[96];
                std::snprintf(bl, sizeof(bl), "[ACT%s] %.14s R:%d %s",
                              b.is_amphibious_assault ? "/ANF" : "", pn, b.rounds,
                              engine::military::terrain_name_es(b.terrain));
                draw_bitmap_text(app->renderer, tx, ry, bl, kTextWarn, 1, maxw);
                ry += 12;
            }
            const std::size_t cnt = app->mil.battle_report_count();
            if (cnt == 0U && app->mil.active_battles().empty()) {
                draw_bitmap_text(app->renderer, tx, ry + 8, "SIN COMBATES REGISTRADOS AÚN.", kTextMuted, 1, maxw);
                draw_bitmap_text(app->renderer, tx, ry + 22, "ORDENA MOVER UN EJÉRCITO A UN ENEMIGO.", kTextMuted, 1, maxw);
            } else {
                const std::size_t start = static_cast<std::size_t>(app->mil_log_page) * 4U;
                for (std::size_t k = 0; k < 4U && (start + k) < cnt; ++k) {
                    const auto* rep = app->mil.recent_battle(start + k);
                    if (rep == nullptr) continue;
                    const char* pn = (rep->target_province_id < app->world.provinces.size())
                                         ? app->world.provinces[rep->target_province_id].name.c_str()
                                         : "?";
                    char l1[96], l2[96];
                    std::snprintf(l1, sizeof(l1), "#%u %.12s %s%s%s",
                                  rep->battle_id, pn,
                                  engine::military::battle_outcome_es(rep->outcome),
                                  rep->is_amphibious_assault ? " [ANF]" : "",
                                  rep->province_captured ? " [OCUP]" : "");
                    if (rep->embarked_casualties > 0) {
                        std::snprintf(l2, sizeof(l2), "R:%d BAJ A:%d D:%d EMB:%d",
                                      rep->rounds, rep->attacker_total_lost, rep->defender_total_lost,
                                      rep->embarked_casualties);
                    } else {
                        std::snprintf(l2, sizeof(l2), "R:%d BAJ A:%d D:%d %s DEF%+d%%",
                                      rep->rounds, rep->attacker_total_lost, rep->defender_total_lost,
                                      engine::military::terrain_name_es(rep->terrain), rep->defender_bonus_pct);
                    }
                    draw_bitmap_text(app->renderer, tx, ry, l1, kTextCream, 1, maxw);
                    draw_bitmap_text(app->renderer, tx, ry + 10, l2, kTextMuted, 1, maxw);
                    ry += 25;
                }
            }
        } else {
            // Tab TERR: Terreno táctico, infraestructura anti pay-to-win y historial
            draw_btn_offset(kMilBtnLogPrev, false, kTextCream);
            draw_btn_offset(kMilBtnLogNext, false, kTextCream);
            const std::uint16_t pid = app->render_opts.selected_province;
            draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 40, "TERRENO E INFRAESTRUCTURA", kTextBrass, 1, 210);
            const engine::military::ProvinceInfrastructure* pinfra = nullptr;
            bool is_coastal_sel = false;
            if (pid < app->world.provinces.size()) {
                const auto* ti = app->mil.province_terrain(pid);
                const auto tm = app->mil.terrain_modifier_for_province(pid);
                pinfra = app->mil.province_infrastructure(pid);
                is_coastal_sel = app->world.provinces[pid].is_coastal;
                const bool has_coal = app->mil.nation_has_coal_for_rail(app->world.provinces[pid].nation_id);
                const char* rail_st = (pinfra && pinfra->has_railroad) ? (has_coal ? "ACT(250%)" : "SIN CARBÓN")
                                                                        : ((pinfra && pinfra->railroad_building) ? "EN OBRA" : "NO");
                const char* port_st = (pinfra && pinfra->has_harbor) ? "SÍ(-50%)"
                                                                      : ((pinfra && pinfra->harbor_building) ? "EN OBRA" : "NO");
                char t1[96], t2[96], t3[96];
                std::snprintf(t1, sizeof(t1), "PROV: %.22s (%s)",
                              app->world.provinces[pid].name.c_str(),
                              is_coastal_sel ? "COSTA" : "INT.");
                std::snprintf(t2, sizeof(t2), "%s | VEL:%d%% ATQ:%d%% DEF:%d%%",
                              ti ? engine::military::terrain_name_es(ti->primary_terrain) : "?",
                              tm.land_speed_pct, tm.attacker_power_pct, tm.defender_power_pct);
                std::snprintf(t3, sizeof(t3), "FERRO:%s | PUERTO:%s", rail_st, port_st);
                draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 55, t1, kTextCream, 1, maxw);
                draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 67, t2, kTextGood, 1, maxw);
                draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 79, t3,
                                 (pinfra && pinfra->has_railroad && !has_coal) ? kTextWarn : Color{118, 224, 192, 255}, 1, maxw);
            }
            const auto& md = app->mil.diagnostics();
            char ds1[96], ds2[96];
            std::snprintf(ds1, sizeof(ds1), "EJÉR:%zu BAT:%llu OCUP:%llu FER:%llu PUE:%llu",
                          app->mil.armies().size(),
                          static_cast<unsigned long long>(md.battles_finished),
                          static_cast<unsigned long long>(md.occupations_completed),
                          static_cast<unsigned long long>(md.railroads_built),
                          static_cast<unsigned long long>(md.harbors_built));
            std::snprintf(ds2, sizeof(ds2), "MANT:%llu ESC:%llu G.TR:%llu CHK:%08X",
                          static_cast<unsigned long long>(md.upkeep_cycles),
                          static_cast<unsigned long long>(md.upkeep_shortages),
                          static_cast<unsigned long long>(md.neutral_trespass_wars),
                          static_cast<unsigned int>(md.military_checksum & 0xFFFFFFFFULL));
            draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 95, ds1, kTextBrass, 1, maxw);
            draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 107, ds2, kTextMuted, 1, maxw);

            SDL_RenderDrawLine(app->renderer, ox + kMilPanelX + 4, oy + kMilPanelY + 121, ox + kMilPanelX + kMilPanelW - 4, oy + kMilPanelY + 121);
            draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 127, "HISTORIAL DE CAMBIOS TERRITORIALES:", kTextBrass, 1, maxw);
            const std::size_t tc = app->mil.territory_history_count();
            if (tc == 0U) {
                draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 143, "SIN OCUPACIONES REGISTRADAS.", kTextMuted, 1, maxw);
            } else {
                const std::size_t st = static_cast<std::size_t>(app->mil_log_page) * 4U;
                for (std::size_t k = 0; k < 4U && (st + k) < tc; ++k) {
                    const auto* r = app->mil.recent_territory_change(st + k);
                    if (r == nullptr) continue;
                    const char* pn = (r->province_id < app->world.provinces.size()) ? app->world.provinces[r->province_id].name.c_str() : "?";
                    const char* nn = (r->new_owner < app->world.nations.size()) ? app->world.nations[r->new_owner].name.c_str() : "?";
                    char hl[96];
                    std::snprintf(hl, sizeof(hl), "#%u %.14s -> %.14s", r->change_id, pn, nn);
                    draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 143 + static_cast<int>(k) * 14, hl, kTextCream, 1, maxw);
                }
            }
            const bool rail_dis = (pinfra == nullptr || pinfra->has_railroad || pinfra->railroad_building);
            const bool port_dis = (pinfra == nullptr || !is_coastal_sel || pinfra->has_harbor || pinfra->harbor_building);
            draw_btn_offset(kMilBtnBuildRail, pinfra != nullptr && pinfra->railroad_building,
                            rail_dis ? kTextMuted : Color{118, 224, 192, 255});
            draw_btn_offset(kMilBtnBuildHarbor, pinfra != nullptr && pinfra->harbor_building,
                            port_dis ? kTextMuted : Color{108, 212, 240, 255});
        }

        // Pie de estado militar común (último suceso en español)
        SDL_RenderDrawLine(app->renderer, ox + kMilPanelX + 4, oy + kMilPanelY + 236, ox + kMilPanelX + kMilPanelW - 4, oy + kMilPanelY + 236);
        draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 244, app->mil.last_status_message(), kTextBrass, 1, maxw);
        char mfoot[64];
        std::snprintf(mfoot, sizeof(mfoot), "TECLA B: PANEL | ESC: CANCELAR ORDEN");
        draw_bitmap_text(app->renderer, tx, oy + kMilPanelY + 258, mfoot, kTextMuted, 1, maxw);
    }

    // 2c-bis. Panel de IA, Diplomacia, Inteligencia y Doctrina
    if (app->show_ai_panel && !app->world.nations.empty()) {
        const SDL_Rect apanel{ox + kAIPanelX, oy + kAIPanelY, kAIPanelW, kAIPanelH};
        set_color(app->renderer, kBarBg);
        SDL_RenderFillRect(app->renderer, &apanel);
        set_color(app->renderer, kBarBorder);
        SDL_RenderDrawRect(app->renderer, &apanel);
        SDL_RenderDrawLine(app->renderer, ox + kAIPanelX, oy + kAIPanelY + 15, ox + kAIPanelX + kAIPanelW, oy + kAIPanelY + 15);

        const std::uint8_t nid = (app->selected_nation < app->world.nations.size()) ? app->selected_nation : 0U;
        const auto* na = app->ai.nation_ai(nid);
        char ahdr[96];
        std::snprintf(ahdr, sizeof(ahdr), "IA/DIP/INT — %s (%s)",
                      app->world.nations[nid].name.c_str(),
                      (na && na->ai_controlled) ? "IA" : "JUG");
        draw_bitmap_text(app->renderer, ox + kAIPanelX + 6, oy + kAIPanelY + 4, ahdr, kTextBrass, 1, kAIPanelW - 12);

        draw_btn_offset(kAIBtnTabRes, app->ai_tab == AITab::Summary, kTextCream);
        draw_btn_offset(kAIBtnTabDec, app->ai_tab == AITab::Decisions, kTextCream);
        draw_btn_offset(kAIBtnTabDip, app->ai_tab == AITab::Diplomacy, kTextCream);
        draw_btn_offset(kAIBtnTabInt, app->ai_tab == AITab::Intel, kTextCream);
        draw_btn_offset(kAIBtnTabDoc, app->ai_tab == AITab::Doctrine, kTextCream);
        draw_btn_offset(kAIBtnNatPrev, false, kTextBrass);
        draw_btn_offset(kAIBtnNatNext, false, kTextBrass);
        draw_btn_offset(kAIBtnStepD, false, kTextBrass);
        draw_btn_offset(kAIBtnAutoAll, app->ai_all_auto, app->ai_all_auto ? Color{120, 230, 140, 255} : kTextCream);
        draw_btn_offset(kAIBtnClose, false, kTextMuted);

        const int tx = ox + kAIPanelX + 6;
        const int maxw = kAIPanelW - 12;
        const int body_y = oy + kAIPanelY + 38;

        if (app->ai_tab == AITab::Summary && na != nullptr) {
            const auto ev = app->ai.evaluate_nation_metrics(nid);
            const auto& pw = na->personality.weights();
            const auto& tr = na->threats.last_report();
            char ln[128];
            std::snprintf(ln, sizeof(ln), "PERFIL: %s | POP.GLOBAL: %d%%",
                          engine::ai::personality_name_es(na->personality.profile()),
                          ev.global_popularity);
            draw_bitmap_text(app->renderer, tx, body_y, ln, kTextBrass, 1, maxw);

            std::snprintf(ln, sizeof(ln), "EXP:%d DEF:%d ECO:%d MIL:%d DIP:%d OPO:%d",
                          pw.expansion, pw.defense, pw.economy, pw.military, pw.diplomacy, pw.opportunism);
            draw_bitmap_text(app->renderer, tx, body_y + 13, ln, kTextCream, 1, maxw);

            std::snprintf(ln, sizeof(ln), "PROV:%d UDS:%d FZA:%d SAL:%lld DIN:%lld",
                          ev.province_count, ev.total_units, ev.total_strength,
                          static_cast<long long>(ev.econ_balance), static_cast<long long>(ev.money_stock));
            draw_bitmap_text(app->renderer, tx, body_y + 27, ln, kTextCream, 1, maxw);

            std::snprintf(ln, sizeof(ln), "PLAN ECO: %s", na->last_econ_plan.summary);
            draw_bitmap_text(app->renderer, tx, body_y + 41, ln, kTextMuted, 1, maxw);

            std::snprintf(ln, sizeof(ln), "AMENAZA:%d/100 RATIO:%d%% FRENTES:%d 2FR:%s",
                          tr.total_threat_score, tr.power_ratio_pct, tr.active_war_fronts,
                          tr.two_front_risk ? "SÍ" : "NO");
            draw_bitmap_text(app->renderer, tx, body_y + 55, ln,
                             tr.two_front_risk ? Color{240, 120, 100, 255} : kTextCream, 1, maxw);

            draw_bitmap_text(app->renderer, tx, body_y + 71, "OBJETIVOS ACTIVOS:", kTextBrass, 1, maxw);
            const auto& goals = na->goals.goals();
            if (goals.empty()) {
                draw_bitmap_text(app->renderer, tx, body_y + 84, "(Pulse +1D para evaluar estrategia)", kTextMuted, 1, maxw);
            } else {
                for (std::size_t k = 0; k < std::min<std::size_t>(4U, goals.size()); ++k) {
                    std::snprintf(ln, sizeof(ln), "[%d] %s", goals[k].priority_score, engine::ai::goal_type_es(goals[k].type));
                    draw_bitmap_text(app->renderer, tx, body_y + 84 + static_cast<int>(k) * 12, ln, kTextCream, 1, maxw);
                }
            }

            draw_bitmap_text(app->renderer, tx, body_y + 138, "CAMPAÑAS ACTIVAS:", kTextBrass, 1, maxw);
            const auto& camps = na->planner.campaigns();
            if (camps.empty()) {
                draw_bitmap_text(app->renderer, tx, body_y + 151, "Ninguna operación militar en curso", kTextMuted, 1, maxw);
            } else {
                for (std::size_t k = 0; k < std::min<std::size_t>(3U, camps.size()); ++k) {
                    std::snprintf(ln, sizeof(ln), "#%u %s (%s, R:%d%%)",
                                  camps[k].campaign_id, engine::ai::campaign_kind_es(camps[k].kind),
                                  engine::ai::campaign_status_es(camps[k].status), camps[k].estimated_risk_pct);
                    draw_bitmap_text(app->renderer, tx, body_y + 151 + static_cast<int>(k) * 12, ln, kTextCream, 1, maxw);
                }
            }

            std::snprintf(ln, sizeof(ln), "DEC:%d REC:%d DIP:%d ESP:%d RET:%d ERR:%d",
                          ev.decisions_made, ev.units_recruited, ev.diplomatic_actions,
                          ev.espionage_ops_run, ev.retreats_ordered, ev.planning_errors);
            draw_bitmap_text(app->renderer, tx, body_y + 190, ln, kTextMuted, 1, maxw);
        } else if (app->ai_tab == AITab::Decisions && na != nullptr) {
            const std::size_t total = na->decisions.count();
            const std::size_t per_pg = 5U;
            const std::size_t start = static_cast<std::size_t>(app->ai_page) * per_pg;
            draw_bitmap_text(app->renderer, tx, body_y, "DECISIONES RECIENTES Y MOTIVOS:", kTextBrass, 1, maxw);
            if (total == 0U) {
                draw_bitmap_text(app->renderer, tx, body_y + 16, "Sin decisiones aún. Pulse +1D o AUTO.", kTextMuted, 1, maxw);
            } else {
                for (std::size_t i = 0; i < per_pg && (start + i) < total; ++i) {
                    const auto* d = na->decisions.recent(start + i);
                    if (!d) continue;
                    const int ry = body_y + 14 + static_cast<int>(i) * 34;
                    char hl[128];
                    std::snprintf(hl, sizeof(hl), "[%s] P:%d ALT:%d %s",
                                  d->category, d->winning_score, d->alternatives_evaluated, d->doctrine_ref);
                    draw_bitmap_text(app->renderer, tx, ry, hl, kTextBrass, 1, maxw);
                    draw_bitmap_text(app->renderer, tx, ry + 10, d->action_summary, kTextCream, 1, maxw);
                    if (std::strlen(d->action_summary) > 48) {
                        draw_bitmap_text(app->renderer, tx, ry + 20, d->action_summary + 48, kTextMuted, 1, maxw);
                    }
                }
            }
            draw_btn_offset(kAIBtnPgPrev, false, kTextCream);
            draw_btn_offset(kAIBtnPgNext, false, kTextCream);
        } else if (app->ai_tab == AITab::Diplomacy) {
            char hl[128];
            std::snprintf(hl, sizeof(hl), "POPULARIDAD:%d%% | GUERRAS:%u | ALIADOS:%u",
                          app->ai.diplomacy().global_popularity(nid),
                          app->ai.diplomacy().count_active_wars(nid),
                          app->ai.diplomacy().count_allies(nid));
            draw_bitmap_text(app->renderer, tx, body_y, hl, kTextBrass, 1, maxw);
            int row = 0;
            for (std::size_t j = 0; j < app->world.nations.size() && row < 6; ++j) {
                if (j == nid) continue;
                const auto& rel = app->ai.diplomacy().relation(nid, static_cast<std::uint8_t>(j));
                Color rc = kTextCream;
                if (rel.state == engine::ai::DiplomaticState::War) rc = Color{240, 110, 95, 255};
                else if (rel.state == engine::ai::DiplomaticState::Alliance) rc = Color{115, 225, 145, 255};
                std::snprintf(hl, sizeof(hl), "%.10s: %s (O:%+d C:%d F:%u)",
                              app->world.nations[j].name.c_str(),
                              engine::ai::diplomatic_state_es(rel.state),
                              rel.opinion, rel.trust, rel.shared_borders);
                draw_bitmap_text(app->renderer, tx, body_y + 15 + row * 13, hl, rc, 1, maxw);
                ++row;
            }
            draw_bitmap_text(app->renderer, tx, body_y + 98, "HISTORIAL DIPLOMÁTICO:", kTextBrass, 1, maxw);
            for (std::size_t k = 0; k < std::min<std::size_t>(5U, app->ai.diplomacy().event_count()); ++k) {
                const auto* ev = app->ai.diplomacy().recent_event(k);
                if (!ev) continue;
                draw_bitmap_text(app->renderer, tx, body_y + 111 + static_cast<int>(k) * 12, ev->summary,
                                 ev->is_betrayal ? Color{240, 120, 90, 255} : kTextCream, 1, maxw);
            }
            draw_btn_offset(kAIBtnDipWar, false, Color{240, 120, 100, 255});
            draw_btn_offset(kAIBtnDipPact, false, kTextCream);
            draw_btn_offset(kAIBtnDipAlly, false, Color{120, 230, 145, 255});
            draw_btn_offset(kAIBtnDipAcc, false, kTextBrass);
        } else if (app->ai_tab == AITab::Intel) {
            char hl[128];
            std::snprintf(hl, sizeof(hl), "OPS ACTIVAS:%u | TOTAL:%llu ÉX:%llu DET:%llu",
                          app->ai.intelligence().active_ops_count(nid),
                          static_cast<unsigned long long>(app->ai.intelligence().ops_launched()),
                          static_cast<unsigned long long>(app->ai.intelligence().ops_succeeded()),
                          static_cast<unsigned long long>(app->ai.intelligence().ops_detected()));
            draw_bitmap_text(app->renderer, tx, body_y, hl, kTextBrass, 1, maxw);
            draw_bitmap_text(app->renderer, tx, body_y + 14, "NIEBLA DE GUERRA (VISTA DE LA NACIÓN):", kTextMuted, 1, maxw);
            int row = 0;
            for (std::size_t j = 0; j < app->world.nations.size() && row < 6; ++j) {
                if (j == nid) continue;
                const auto* fi = app->ai.intelligence().foreign_intel(nid, static_cast<std::uint8_t>(j));
                if (!fi) continue;
                std::snprintf(hl, sizeof(hl), "%.10s: %s C:%d%% FZ:%d DIN:%lld",
                              app->world.nations[j].name.c_str(),
                              engine::ai::knowledge_level_es(fi->level),
                              fi->confidence_pct, fi->estimated_total_strength,
                              static_cast<long long>(fi->estimated_money));
                draw_bitmap_text(app->renderer, tx, body_y + 28 + row * 13, hl, kTextCream, 1, maxw);
                ++row;
            }
            draw_bitmap_text(app->renderer, tx, body_y + 110, "REGISTRO DE ESPIONAJE:", kTextBrass, 1, maxw);
            for (std::size_t k = 0; k < std::min<std::size_t>(4U, app->ai.intelligence().event_count()); ++k) {
                const auto* ie = app->ai.intelligence().recent_event(k);
                if (!ie) continue;
                draw_bitmap_text(app->renderer, tx, body_y + 123 + static_cast<int>(k) * 12, ie->summary,
                                 ie->detected ? Color{240, 120, 90, 255} : kTextCream, 1, maxw);
            }
            draw_btn_offset(kAIBtnIntRec, false, kTextCream);
            draw_btn_offset(kAIBtnIntEco, false, kTextCream);
            draw_btn_offset(kAIBtnIntCnt, false, Color{120, 225, 225, 255});
            draw_btn_offset(kAIBtnIntSab, false, Color{240, 140, 80, 255});
        } else if (app->ai_tab == AITab::Doctrine) {
            const auto& ents = app->ai.doctrine().entries();
            char hl[128];
            std::snprintf(hl, sizeof(hl), "DOCTRINA OFFLINE: %zu PRINCIPIOS (JSON+BASE)", ents.size());
            draw_bitmap_text(app->renderer, tx, body_y, hl, kTextBrass, 1, maxw);
            const std::size_t per_pg = 5U;
            const std::size_t start = static_cast<std::size_t>(app->ai_page) * per_pg;
            for (std::size_t i = 0; i < per_pg && (start + i) < ents.size(); ++i) {
                const auto& e = ents[start + i];
                const int ry = body_y + 15 + static_cast<int>(i) * 32;
                std::snprintf(hl, sizeof(hl), "#%u [%s] %s (P:%d C:%d%%)",
                              e.id, engine::ai::doctrine_category_es(e.category),
                              e.name.c_str(), e.priority, e.confidence_pct);
                draw_bitmap_text(app->renderer, tx, ry, hl, kTextBrass, 1, maxw);
                draw_bitmap_text(app->renderer, tx, ry + 10, e.description.c_str(), kTextCream, 1, maxw);
                std::snprintf(hl, sizeof(hl), "Fuente: %s", e.source.c_str());
                draw_bitmap_text(app->renderer, tx, ry + 20, hl, kTextMuted, 1, maxw);
            }
            draw_btn_offset(kAIBtnPgPrev, false, kTextCream);
            draw_btn_offset(kAIBtnPgNext, false, kTextCream);
        }

        SDL_RenderDrawLine(app->renderer, ox + kAIPanelX + 4, oy + kAIPanelY + 254,
                           ox + kAIPanelX + kAIPanelW - 4, oy + kAIPanelY + 254);
        char afoot[96];
        std::snprintf(afoot, sizeof(afoot), "Y: PANEL | TICKS:%llu ULT:%lluUS | ESC: CERRAR",
                      static_cast<unsigned long long>(app->ai.diagnostics().eval_ticks_total),
                      static_cast<unsigned long long>(app->ai.diagnostics().last_eval_us));
        draw_bitmap_text(app->renderer, tx, oy + kAIPanelY + 260, afoot, kTextMuted, 1, maxw);
    }

    // 2d. Modal Selector de Escenario y Modo
    render_scenario_modal(*app, ox, oy);

    // 3. Barra inferior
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

    char line1[180] = {};
    char line2[180] = {};

    if (app->mode == engine::geo::WorldGenerationMode::RealWorld) {
        const auto* period = active_real_period(*app);
        const auto* reg = (period != nullptr && inspect_pid != engine::world::kNoProvince)
            ? find_real_region_for_province(*period, app->real_ctx, inspect_pid)
            : nullptr;
        const auto* pe = (inspect_pid != engine::world::kNoProvince) ? app->econ.province_economy(inspect_pid) : nullptr;
        if (reg != nullptr) {
            char pop_s[24] = "Desconocido", area_s[32] = "Desconocido", gdp_s[32] = "Desconocido";
            if (reg->stat(engine::geo::RegionalStatIndex::Population).known) {
                format_compact_number(reg->stat(engine::geo::RegionalStatIndex::Population).value, pop_s, sizeof(pop_s));
            }
            if (reg->stat(engine::geo::RegionalStatIndex::AreaKm2).known) {
                char num_a[24];
                format_compact_number(reg->stat(engine::geo::RegionalStatIndex::AreaKm2).value, num_a, sizeof(num_a));
                std::snprintf(area_s, sizeof(area_s), "%s KM²", num_a);
            }
            if (reg->stat(engine::geo::RegionalStatIndex::GdpMioEur).known) {
                char num_g[24];
                format_compact_number(reg->stat(engine::geo::RegionalStatIndex::GdpMioEur).value, num_g, sizeof(num_g));
                std::snprintf(gdp_s, sizeof(gdp_s), "%s M€", num_g);
            }
            const auto* bind = app->real_ctx.find_binding(inspect_pid);
            std::snprintf(
                line1, sizeof(line1),
                "%s %s (%s) | POB:%s | ÁREA:%s | PIB:%s | %s%s",
                (inspect_pid == app->render_opts.selected_province) ? "SEL" : "CUR",
                reg->name.c_str(),
                reg->official_code.c_str(),
                pop_s,
                area_s,
                gdp_s,
                (pe != nullptr) ? engine::economy::resource_name_es(pe->primary_resource) : "DATO",
                (bind != nullptr && bind->is_approximation) ? " [APROX*]" : "");
        } else {
            std::snprintf(line1, sizeof(line1),
                          "HAZ CLIC EN CUALQUIER REGIÓN | USA 'INFO' PARA VER ESTADÍSTICAS, RECURSOS Y FUENTES.");
        }
        std::snprintf(
            line2, sizeof(line2),
            "REAL | %s | %s | REG:%zu | CIUD:%zu | RÍOS:%zu | REC:%zu | SIN CONEXIÓN",
            (period != nullptr) ? period->title_es.c_str() : "ALEMANIA",
            engine::geo::detail_level_name_es(app->real_detail),
            app->world.provinces.size(),
            app->real_ctx.cities.size(),
            app->real_ctx.rivers.size(),
            app->real_ctx.resources.size());
    } else {
        if (inspect_pid != engine::world::kNoProvince && inspect_pid < app->world.provinces.size()) {
            const auto& p = app->world.provinces[inspect_pid];
            const auto& n = app->world.nations[p.nation_id];
            const auto* pe = app->econ.province_economy(inspect_pid);
            if (pe != nullptr) {
                std::snprintf(line1, sizeof(line1), "%s #%u %s | %s | %s:%lld %s (%d%%) | +%lld$ | %s",
                              (inspect_pid == app->render_opts.selected_province) ? "SEL" : "CUR",
                              static_cast<unsigned int>(p.id + 1), p.name.c_str(), n.name.c_str(),
                              engine::economy::resource_name_es(pe->primary_resource),
                              static_cast<long long>(pe->effective_production),
                              engine::economy::resource_unit_es(pe->primary_resource),
                              static_cast<int>(pe->modifier_pct),
                              static_cast<long long>(pe->tax_income),
                              p.is_coastal ? "COSTA" : "INTERIOR");
            }
        } else {
            std::snprintf(line1, sizeof(line1), "%s", engine::localization::tr(engine::localization::StringId::LabelClickHint));
        }
        const auto& r = app->world.report;
        std::snprintf(line2, sizeof(line2), "MODO PROCEDURAL | PROV:%d NAC:%d TIERRA:%.1f%% CICLO:%llu %s",
                      r.province_count, r.nation_count, static_cast<double>(r.land_ratio) * 100.0,
                      static_cast<unsigned long long>(app->econ.diagnostics().cycles_processed),
                      r.valid ? "OK" : "AVISO");
    }

    draw_bitmap_text(app->renderer, ox + 8, by + 6, line1, kTextCream, 1, kLogicalWidth - 16);
    draw_bitmap_text(app->renderer, ox + 8, by + 20, line2, kTextMuted, 1, kLogicalWidth - 16);

    SDL_RenderPresent(app->renderer);
    return true;
}

void on_shutdown(void* user_data) noexcept {
    auto* app = static_cast<IronFrontApp*>(user_data);
    if (app == nullptr) return;
    if (app->map_texture != nullptr) { SDL_DestroyTexture(app->map_texture); app->map_texture = nullptr; }
    if (app->renderer != nullptr) { SDL_DestroyRenderer(app->renderer); app->renderer = nullptr; }
    if (app->window != nullptr) { SDL_DestroyWindow(app->window); app->window = nullptr; }
    SDL_Quit();
}

#if defined(__EMSCRIPTEN__)
void emscripten_tick(void* user_data) {
    auto* app = static_cast<IronFrontApp*>(user_data);
    if (app == nullptr) { emscripten_cancel_main_loop(); return; }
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
        std::fprintf(stderr, "Error al inicializar el motor: %s (%s)\n",
                     engine::core::to_string(init_error.code), init_error.message);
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
        ENGINE_LOG_FATAL("runtime", "Error al iniciar bucle principal: %s (%s)",
                         engine::core::to_string(start_error.code), start_error.message);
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
