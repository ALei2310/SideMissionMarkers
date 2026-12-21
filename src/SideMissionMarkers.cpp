// SideMissionMarkers - standalone ViceHook plugin for GTA VI story mode.
//
// Adds map markers for GTA VI side missions (57 trigger spots across 15 missions),
// with native description cards on the pause map and a per-mission Show setting
// (Closest / All / None / 1..N specific trigger).
//
// No VISE, no extra menu. Settings live in SideMissionMarkers.ini next to the .asi.
// Hotkeys (Ctrl+Alt+...): 7 toggle the markers, 8 open the config panel.
//
// Built for game_scarlett_master.exe build 1.0.2.1 (PE timestamp 1794606036).

#include <windows.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cstdarg>
#include <cctype>
#include <cmath>

#include "vicehook/main.h"
#include "vicehook/natives.h"
#include "vicehook/nativecaller.h"
#include "side.h"

static constexpr uint32_t kGameBuild = 1794606036u;
static constexpr uint64_t kBlipRemoveNative = 0xB8555AB50D3C3625ull;  // MAP::REMOVE_BLIP (i32* out-ref, legacy fallback)

static HMODULE g_self = nullptr;
static char g_dir[MAX_PATH] = {};
static char g_ini[MAX_PATH] = {};
static char g_log[MAX_PATH] = {};

// ---------------------------------------------------------------------------
// Logging and notifications
// ---------------------------------------------------------------------------
static void fileLog(const char* fmt, ...) {
    if (!g_log[0]) return;
    char text[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    FILE* f = nullptr;
    if (fopen_s(&f, g_log, "a") == 0 && f) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        fprintf(f, "[%02d:%02d:%02d] %s\n", t.wHour, t.wMinute, t.wSecond, text);
        fclose(f);
    }
}

static void notice(const char* fmt, ...) {
    char text[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    showNotification(text);
    fileLog("%s", text);
}

static uint32_t joaat32(const char* s) {
    uint32_t h = 0;
    for (; *s; ++s) {
        uint8_t c = uint8_t(*s);
        if (c >= 'A' && c <= 'Z') c = uint8_t(c - 'A' + 'a');
        h += c;
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

// ---------------------------------------------------------------------------
// Side mission groups + per-mission "Show" setting
//   Show = Closest | All | None | 1..N (specific trigger marker of that mission)
// ---------------------------------------------------------------------------
enum { SIDE_SHOW_CLOSEST = -3, SIDE_SHOW_ALL = -2, SIDE_SHOW_NONE = -1 };
struct MissionGroup {
    const char* name;
    int first;
    int count;
    int nearestGroup;
    int show;  // SIDE_SHOW_* or 0-based marker index within the mission
};
static constexpr int kMaxMissionGroups = 32;
static MissionGroup g_missionGroups[kMaxMissionGroups] = {};
static int g_missionGroupCount = 0;
static int g_entryGroup[kSideMissionCount] = {};
static int g_entryInGroup[kSideMissionCount] = {};

static void buildMissionGroups() {
    if (g_missionGroupCount > 0) return;
    for (int i = 0; i < kSideMissionCount; ++i) {
        const char* nm = kSideMissions[i].name;
        int g = -1;
        for (int k = 0; k < g_missionGroupCount; ++k) {
            if (g_missionGroups[k].name && strcmp(g_missionGroups[k].name, nm) == 0) { g = k; break; }
        }
        if (g < 0 && g_missionGroupCount < kMaxMissionGroups) {
            g = g_missionGroupCount++;
            MissionGroup& mg = g_missionGroups[g];
            mg.name = nm;
            mg.first = i;
            mg.count = 0;
            mg.nearestGroup = kSideMissions[i].nearestGroup;
            mg.show = mg.nearestGroup > 0 ? SIDE_SHOW_CLOSEST : SIDE_SHOW_ALL;
        }
        if (g >= 0) {
            g_entryGroup[i] = g;
            g_entryInGroup[i] = g_missionGroups[g].count++;
        }
    }
    for (int g = 0; g < g_missionGroupCount; ++g) {
        for (int i = 0; i < kSideMissionCount; ++i) {
            if (g_entryGroup[i] == g) { g_missionGroups[g].first = i; break; }
        }
    }
}

static int sideShowOptionCount(int g) {
    return g >= 0 && g < g_missionGroupCount ? 3 + g_missionGroups[g].count : 0;
}

static int sideShowOptionAt(int g, int opt) {
    // options: 0 = Closest, 1 = All, 2 = None, 3.. = specific marker 1..N
    (void)g;
    if (opt <= 0) return SIDE_SHOW_CLOSEST;
    if (opt == 1) return SIDE_SHOW_ALL;
    if (opt == 2) return SIDE_SHOW_NONE;
    return opt - 3;  // 0-based marker index
}

static int sideShowIndexOf(int g, int show) {
    if (show == SIDE_SHOW_CLOSEST) return 0;
    if (show == SIDE_SHOW_ALL) return 1;
    if (show == SIDE_SHOW_NONE) return 2;
    const int count = (g >= 0 && g < g_missionGroupCount) ? g_missionGroups[g].count : 0;
    if (show >= 0 && show < count) return 3 + show;
    return 1;
}

static void sideShowLabel(int show, char* buf, size_t cap) {
    if (show == SIDE_SHOW_CLOSEST) snprintf(buf, cap, "Closest");
    else if (show == SIDE_SHOW_ALL) snprintf(buf, cap, "All");
    else if (show == SIDE_SHOW_NONE) snprintf(buf, cap, "None");
    else snprintf(buf, cap, "%d", show + 1);
}

// ---------------------------------------------------------------------------
// Config (SideMissionMarkers.ini)
// ---------------------------------------------------------------------------
struct Config {
    int sideVk = '7';
    int configVk = '8';
    bool sideMarkers = true;
    uint32_t sideStyleHash = 0xFAAB68A9u;  // VH_MARKER_FRIENDLY (not OBJECTIVE: avoids in-world objective HUD)
};
static Config g_cfg;

static int readKeyIni(const char* key, int defVk) {
    char buf[32] = {};
    GetPrivateProfileStringA("SideMissionMarkers", key, "", buf, sizeof buf, g_ini);
    if (!buf[0]) return defVk;
    if (buf[1] == 0) {
        const SHORT v = VkKeyScanA(buf[0]);
        if (v != -1) return v & 0xFF;
    }
    return int(strtol(buf, nullptr, 0));
}

static void loadSideShow() {
    buildMissionGroups();
    for (int g = 0; g < g_missionGroupCount; ++g) {
        MissionGroup& mg = g_missionGroups[g];
        char key[32];
        snprintf(key, sizeof key, "show_%02d", g);
        char val[64] = {};
        GetPrivateProfileStringA("SideMissions", key, "", val, sizeof val, g_ini);
        int mode = mg.show;
        if (_stricmp(val, "closest") == 0) mode = SIDE_SHOW_CLOSEST;
        else if (_stricmp(val, "all") == 0) mode = SIDE_SHOW_ALL;
        else if (_stricmp(val, "none") == 0) mode = SIDE_SHOW_NONE;
        else if (val[0] >= '1' && val[0] <= '9') {
            const int n = atoi(val);
            if (n >= 1 && n <= mg.count) mode = n - 1;
        }
        mg.show = mode;
    }
}

static void saveSideShow() {
    for (int g = 0; g < g_missionGroupCount; ++g) {
        const MissionGroup& mg = g_missionGroups[g];
        char key[32], val[32];
        snprintf(key, sizeof key, "show_%02d", g);
        if (mg.show >= 0) snprintf(val, sizeof val, "%d", mg.show + 1);
        else if (mg.show == SIDE_SHOW_CLOSEST) strcpy(val, "closest");
        else if (mg.show == SIDE_SHOW_ALL) strcpy(val, "all");
        else strcpy(val, "none");
        WritePrivateProfileStringA("SideMissions", key, val, g_ini);
    }
}

static void loadConfig() {
    g_cfg.sideVk = readKeyIni("side_key", '7');
    g_cfg.configVk = readKeyIni("config_key", '8');
    g_cfg.sideMarkers = GetPrivateProfileIntA("SideMissionMarkers", "side_markers", 1, g_ini) != 0;
    char style[64] = {};
    GetPrivateProfileStringA("SideMissionMarkers", "side_style", "friendly", style, sizeof style, g_ini);
    if (_stricmp(style, "objective") == 0) g_cfg.sideStyleHash = 0x1857A152u;
    else if (_stricmp(style, "safehouse") == 0) g_cfg.sideStyleHash = 0xFA79D23Fu;
    else if (_stricmp(style, "waypoint") == 0) g_cfg.sideStyleHash = 0x85C4987Bu;
    else if (style[0] == '0' && (style[1] == 'x' || style[1] == 'X'))
        g_cfg.sideStyleHash = uint32_t(strtoul(style, nullptr, 16));
    else g_cfg.sideStyleHash = 0xFAAB68A9u;
    if (g_cfg.sideStyleHash == 0) g_cfg.sideStyleHash = 0xFAAB68A9u;
    loadSideShow();
}

static void saveConfig() {
    WritePrivateProfileStringA("SideMissionMarkers", "side_markers", g_cfg.sideMarkers ? "1" : "0", g_ini);
}

// ---------------------------------------------------------------------------
// Side mission markers
// ---------------------------------------------------------------------------
static volatile LONG g_sideDirty = 0;  // config changed: apply adds/removes in the script tick
static int g_sideBlips[kSideMissionCount] = {};
static bool g_sideSpawned = false;
static int g_sideMade = 0;
static int g_sideSpriteOk = 0, g_sideColourOk = 0, g_sideLabelOk = 0;
static DWORD g_lastNearestCheck = 0;
static DWORD g_lastSpriteCheck = 0;
static int g_spriteChecks = 0;
static bool g_spriteVerified = false;
static float g_lastPx = 0.0f, g_lastPy = 0.0f;
static volatile LONG g_stLang = 0;  // 0 en, 1 es
static bool g_langDetected = false;

struct VhMarkerInfo {
    uint32_t style, sprite, category;
    float scale;
};
using MarkerAddFn = int (*)(Vector3, uint32_t);
using MarkerRemoveFn = BOOL (*)(int);
using MarkerSpriteFn = BOOL (*)(int, uint32_t);
using MarkerColourFn = BOOL (*)(int, uint32_t);
using MarkerNameFn = BOOL (*)(int, uint32_t);
using MarkerInfoFn = BOOL (*)(int, VhMarkerInfo*);
using TextLabelSetFn = BOOL (*)(uint32_t, const char*);
using TextLabelGetFn = int (*)(uint32_t, char*, int);
using TextLabelClearFn = void (*)(uint32_t);
static MarkerAddFn pMarkerAdd = nullptr;
static MarkerRemoveFn pMarkerRemove = nullptr;
static MarkerSpriteFn pMarkerSprite = nullptr;
static MarkerColourFn pMarkerColour = nullptr;
static MarkerNameFn pMarkerName = nullptr;
static MarkerInfoFn pMarkerInfo = nullptr;
static TextLabelSetFn pTextLabelSet = nullptr;
static TextLabelGetFn pTextLabelGet = nullptr;
static TextLabelClearFn pTextLabelClear = nullptr;

static constexpr uint32_t kSideMarkerSprite = 0x84BA40CCu;   // BLIP_MISSION_UNKNOWN (the pink "?" mission icon)
static constexpr uint32_t kSideMarkerColour = 0x550E9B04u;  // VH_MARKER_COLOUR_PINK

static uint32_t g_entryLabel[kSideMissionCount] = {};
static signed char g_entryLabelOk[kSideMissionCount] = {};

static uint32_t entryLabel(int i) {
    if (g_entryLabel[i] != 0) return g_entryLabel[i];
    char key[48];
    snprintf(key, sizeof key, "SIDEMISSION_SIDE_%02d", i);
    uint32_t h = joaat32(key);
    if (h == 0) h = 1;
    g_entryLabel[i] = h;
    g_entryLabelOk[i] = (pTextLabelSet && pTextLabelSet(h, kSideMissions[i].name)) ? 1 : -1;
    if (g_entryLabelOk[i] == 1) ++g_sideLabelOk;
    return h;
}

static void rawRemoveBlipLegacy(int id) {
    __try {
        int32_t handle = id;
        vh::invoke<void>(kBlipRemoveNative, uint64_t(reinterpret_cast<uintptr_t>(&handle)));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

static bool removeSideBlipId(int id) {
    if (id == 0) return true;
    bool ok = false;
    if (pMarkerRemove) ok = pMarkerRemove(id) != 0;
    if (!ok) rawRemoveBlipLegacy(id);
    return ok;
}

static bool rawPlayerPos(float* x, float* y) {
    bool ok = false;
    __try {
        const Entity ped = vh::invoke<Entity>(0x6471F11FF69D8A77ull);  // PLAYER::PLAYER_PED_ID
        if (ped.valid()) {
            const Vector3 p = vh::invoke<Vector3>(0x6C660BB25792A0F9ull, ped, true);  // ENTITY::GET_ENTITY_COORDS
            if (p.x != 0.0f || p.y != 0.0f) {
                *x = p.x;
                *y = p.y;
                ok = true;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    return ok;
}

static int spawnSideBlip(int i) {
    const SideMission& m = kSideMissions[i];
    int id = 0;
    if (pMarkerAdd) {
        Vector3 pos{};
        pos.x = m.x;
        pos.y = m.y;
        pos.z = 0.0f;
        id = pMarkerAdd(pos, g_cfg.sideStyleHash);
    }
    if (id != 0) {
        if (pMarkerSprite && pMarkerSprite(id, kSideMarkerSprite)) ++g_sideSpriteOk;
        if (pMarkerColour && pMarkerColour(id, kSideMarkerColour)) ++g_sideColourOk;
        const uint32_t label = entryLabel(i);
        if (pMarkerName && label && g_entryLabelOk[i] == 1) pMarkerName(id, label);
    }
    g_sideBlips[i] = id;
    if (id != 0) {
        g_spriteVerified = false;
        g_spriteChecks = 0;
    }
    return id;
}

// SET_BLIP_SPRITE right after creating the marker can be dropped; re-apply until mapMarkerInfo reads it back.
static void syncSideMarkerSprites() {
    if (!g_sideSpawned || g_spriteVerified || !pMarkerSprite || !pMarkerInfo) return;
    const DWORD now = GetTickCount();
    if (now - g_lastSpriteCheck < 250) return;
    g_lastSpriteCheck = now;
    ++g_spriteChecks;
    int checked = 0, ok = 0, reapplied = 0;
    for (int i = 0; i < kSideMissionCount; ++i) {
        const int id = g_sideBlips[i];
        if (id == 0) continue;
        ++checked;
        VhMarkerInfo info{};
        if (pMarkerInfo(id, &info) && info.sprite == kSideMarkerSprite) {
            ++ok;
            continue;
        }
        if (pMarkerSprite(id, kSideMarkerSprite)) {
            ++reapplied;
            if (pMarkerName && g_entryLabel[i] != 0 && g_entryLabelOk[i] == 1) pMarkerName(id, g_entryLabel[i]);
        }
    }
    if (checked > 0 && ok == checked) g_spriteVerified = true;
    else if (g_spriteChecks >= 20) g_spriteVerified = true;
}

static int nearestInMission(int g, float px, float py) {
    int best = -1;
    float bestD = 0.0f;
    for (int i = 0; i < kSideMissionCount; ++i) {
        if (g_entryGroup[i] != g) continue;
        const float dx = kSideMissions[i].x - px, dy = kSideMissions[i].y - py;
        const float d = dx * dx + dy * dy;
        if (best < 0 || d < bestD) {
            best = i;
            bestD = d;
        }
    }
    return best;
}

static int countSideBlips() {
    int n = 0;
    for (int i = 0; i < kSideMissionCount; ++i)
        if (g_sideBlips[i] != 0) ++n;
    return n;
}

// Brings the live blips in line with the per-mission Show setting.
static void applySideVisibility(bool writeLog) {
    buildMissionGroups();
    float px = 0.0f, py = 0.0f;
    const bool havePos = rawPlayerPos(&px, &py);
    if (havePos) { g_lastPx = px; g_lastPy = py; }
    int nearest[kMaxMissionGroups];
    for (int g = 0; g < g_missionGroupCount; ++g) nearest[g] = havePos ? nearestInMission(g, px, py) : -1;
    int added = 0, removed = 0;
    for (int i = 0; i < kSideMissionCount; ++i) {
        const int g = g_entryGroup[i];
        const int show = (g >= 0 && g < g_missionGroupCount) ? g_missionGroups[g].show : SIDE_SHOW_ALL;
        bool want = false;
        if (show == SIDE_SHOW_ALL) want = true;
        else if (show == SIDE_SHOW_NONE) want = false;
        else if (show == SIDE_SHOW_CLOSEST) want = havePos && nearest[g] == i;
        else want = (g_entryInGroup[i] == show);
        if (want && g_sideBlips[i] == 0) { spawnSideBlip(i); ++added; }
        else if (!want && g_sideBlips[i] != 0) { removeSideBlipId(g_sideBlips[i]); g_sideBlips[i] = 0; ++removed; }
    }
    const int made = countSideBlips();
    if (writeLog && (added || removed || made != g_sideMade)) {
        fileLog("side-markers: markers now %d/%d (+%d -%d) player %.0f,%.0f", made, kSideMissionCount,
                added, removed, px, py);
    }
    g_sideMade = made;
}

static void logShowSettings() {
    for (int g = 0; g < g_missionGroupCount; ++g) {
        char lbl[32];
        sideShowLabel(g_missionGroups[g].show, lbl, sizeof lbl);
        fileLog("side-markers: show[%02d] %-45s count=%d = %s", g, g_missionGroups[g].name,
                g_missionGroups[g].count, lbl);
    }
}

static void addSideBlips() {
    if (g_sideSpawned) return;
    g_sideSpriteOk = 0;
    g_sideColourOk = 0;
    g_sideSpawned = true;
    InterlockedExchange(&g_sideDirty, 0);
    g_lastNearestCheck = GetTickCount();
    applySideVisibility(false);
    int first = -1;
    for (int i = 0; i < kSideMissionCount; ++i)
        if (g_sideBlips[i] != 0) { first = i; break; }
    VhMarkerInfo info{};
    const bool haveInfo = first >= 0 && pMarkerInfo && pMarkerInfo(g_sideBlips[first], &info);
    const uint32_t hv = getHookVersion();
    fileLog("side-markers: added %d/%d (hook %u.%u.%u; style 0x%08X sprite 0x%08X colour 0x%08X; spriteOk=%d colourOk=%d labelsOk=%d; info=%d style=0x%X sprite=0x%X category=0x%X scale=%.2f; player %.0f,%.0f; first id=%d)",
            g_sideMade, kSideMissionCount, (hv >> 16) & 0xFF, (hv >> 8) & 0xFF, hv & 0xFF, g_cfg.sideStyleHash,
            kSideMarkerSprite, kSideMarkerColour, g_sideSpriteOk, g_sideColourOk, g_sideLabelOk, haveInfo ? 1 : 0,
            info.style, info.sprite, info.category, info.scale, g_lastPx, g_lastPy,
            first >= 0 ? g_sideBlips[first] : 0);
    logShowSettings();
}

static void refreshSideBlips() {
    if (!g_sideSpawned) return;
    const DWORD now = GetTickCount();
    if (now - g_lastNearestCheck < 1000) return;
    g_lastNearestCheck = now;
    applySideVisibility(true);
}

static void removeSideBlips() {
    if (!g_sideSpawned) return;
    int removed = 0, hookFail = 0;
    int ids[kSideMissionCount];
    int n = 0;
    for (int i = 0; i < kSideMissionCount; ++i) {
        if (g_sideBlips[i] != 0) {
            ids[n++] = g_sideBlips[i];
            if (!removeSideBlipId(g_sideBlips[i])) ++hookFail;
            ++removed;
            g_sideBlips[i] = 0;
        }
    }
    int still = 0;
    __try {
        for (int i = 0; i < n; ++i) {
            if (vh::invoke<bool>(0xBF7F4C4E327D05E8ull, ids[i])) ++still;  // MAP::DOES_BLIP_EXIST
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    InterlockedExchange(&g_sideDirty, 0);
    g_sideSpawned = false;
    g_sideMade = 0;
    g_spriteVerified = false;
    g_spriteChecks = 0;
    fileLog("side-markers: removed %d (hookFail=%d stillExist=%d)", removed, hookFail, still);
}

// ---------------------------------------------------------------------------
// Language
// ---------------------------------------------------------------------------
static void detectLanguage() {
    uint32_t id = 0;
    bool ok = false;
    __try {
        id = vh::invoke<uint32_t>(0x397CA033246E825Aull);  // LOCALIZATION::GET_CURRENT_LANGUAGE
        ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    if (ok) {
        switch (id) {
            case 0xc15b10c4u:  // "es"
            case 0x4500ca9au:  // "es-es"
            case 0xa39448f0u:  // "es-mx"
            case 0xdd3ecfefu:  // "es-419"
            case 0xc4064d13u:  // "es-ar"
            case 0xb6b2ed54u:  // "es-arb"
                g_stLang = 1;
                break;
            default:
                g_stLang = 0;
                break;
        }
    }
    g_langDetected = true;
    fileLog("side-markers: game language %s -> %s", ok ? "detected" : "unavailable", g_stLang == 1 ? "es" : "en");
}

static const char* sideMissionDesc(const char* name) {
    if (!name) return "";
    const bool es = InterlockedCompareExchange(&g_stLang, 0, 0) == 1;
    if (strstr(name, "Skunk Apeology")) return es
        ? "Lee un flyer del Skunk Ape de Kirk y llamalo desde tus contactos para arrancar la mision. Te espera de noche cerca del rio Pelican."
        : "Read one of Kirk's Skunk Ape flyers and call the number from your contacts to start the mission. He waits for you at night near the Pelican River.";
    if (strstr(name, "Final Flush")) return es
        ? "Escanea con WAiNK un flyer del movimiento #NoFlushers para que te escriban y empiece la mision The Final Flush."
        : "Scan a #NoFlushers flyer with WAiNK so they text you and the side mission The Final Flush begins.";
    if (strstr(name, "Retest Freddie")) return es
        ? "Moves el contenedor para entrar al bunker de Freddie y esquivar sus minas: un paranoico que te pone mas desafios por plata."
        : "Move the container to get into Freddie's bunker and dodge his mines: a paranoid who keeps giving you harder challenges for cash.";
    if (strstr(name, "McKittrick")) return es
        ? "Lee el aviso de trabajo de Kyle y llamalo: tiene un laburo de fumigacion en McKittrick Farm."
        : "Read Kyle's job notice and call him: he has a fumigation job for you at McKittrick Farm.";
    if (strstr(name, "Gellhorn's Missing")) return es
        ? "Examina los carteles de personas desaparecidas para sumar pistas y desbloquear la mision de los turistas perdidos de Gellhorn."
        : "Examine the missing persons posters to gather clues and unlock the Gellhorn Missing Tourists mission.";
    if (strstr(name, "UFO Abduction")) return es
        ? "Busca un auto abandonado con las puertas abiertas y segui el rastro: es un secuestro alienigena."
        : "Find an abandoned car with its doors open and follow the trail: it's an alien abduction.";
    if (strstr(name, "Defeat Satan")) return es
        ? "Anda de noche a la casa de Circles of Hell cuando este abierto el garaje: dos metaleros estan tirando una fiesta."
        : "Go to the Circles of Hell house at night when the garage is open: two metalheads are throwing a party.";
    if (strstr(name, "Mushroom Trip")) return es
        ? "Encontra el contenedor naranja abierto y come los hongos de la huevera para entrar en trance y hacer el circuito."
        : "Find the open orange container and eat the mushrooms from the carton to enter a trance and run the course.";
    if (strstr(name, "Scarlet Sun")) return es
        ? "Sunshine hace lecturas de aura en el estacionamiento: puede estar en Grayson o en la playa."
        : "Sunshine does aura readings in the parking lot: she may be in Grayson or at the beach.";
    if (strstr(name, "Capri Cops")) return es
        ? "Junta 1 o 2 estrellas de busqueda en el centro de Capri y entregrate: despertas en celdas ocultas."
        : "Get a 1- or 2-star wanted level in downtown Capri and turn yourself in: you wake up in hidden cells.";
    if (strstr(name, "Bring Out the Chimp")) return es
        ? "Habla con los manifestantes de Dodos Rising cerca de la autopista en el sur de VCIA y espera el mensaje de Noah."
        : "Talk to the Dodos Rising protesters near the highway in south VCIA and wait for Noah's message.";
    if (strstr(name, "Sisters of the Sea")) return es
        ? "Encontra a las manifestantes de Dodos Rising afuera del Oceanarium en Catalan Key y espera el mensaje de Rosebud."
        : "Find the Dodos Rising protesters outside the Oceanarium on Catalan Key and wait for Rosebud's message.";
    if (strstr(name, "Russo")) return es
        ? "Jose Bermudez, junto al memorial de Friends of Freedom, dice tener pruebas de que la muerte de Russo fue un montaje."
        : "Jose Bermudez, by the Friends of Freedom memorial, claims to have evidence that Russo's death was staged.";
    if (strstr(name, "No Paws")) return es
        ? "A la noche, Chase -un tipo con traje de zorro- esta acorralado por la policia. Ofrecele una huida antes de que le disparen."
        : "At night, Chase - a man in a fox costume - is cornered by the police. Offer him a way out before they shoot him.";
    if (strstr(name, "Stuntman")) return es
        ? "Un doble de riesgo esta haciendo una promo en Ocean Beach y necesita una mano."
        : "A stuntman is shooting a promo at Ocean Beach and needs a hand.";
    return es ? "Mision secundaria oculta: acercate al punto para descubrir como empezarla."
              : "Hidden side mission: get closer to the spot to discover how to start it.";
}

// ---------------------------------------------------------------------------
// Native map description card for side mission markers.
//
// The pause map asks the game's location system about the focused blip:
//   _FIND_BLIP_LOCATION_AND_INDEX(blip) -> location hash
//   _SET_HIGHLIGHTED_LOCATION(location)
//   _TRY_GET_LOCATION_ZONE_DISPLAY_INFO(location, state, out) -> name/description labels
// then shows the same card the game gives its own mission places.
// Our blips are not in any location record, so we hook the two helper functions the find
// natives wrap: for our marker blips they answer a real zone-display-info hash whose text
// labels are temporarily pointed (via ViceHook textLabelSet) at this marker's title and
// description. Any other blip restores the zone's own text.
// ---------------------------------------------------------------------------
static constexpr uint32_t kCardLocation = 0xA21F22B2u;
//   helperA(0x03CE3A70): void helper(u32* outLocation, u32 blip)
//   helperB(0x03CE3A90): u64  helper(u32 blip) -> (index << 32) | location
static constexpr uint32_t kFindBlipHelperRva = 0x03CE3A70u;
static constexpr uint32_t kFindBlipPackedHelperRva = 0x03CE3A90u;

typedef void (*FindBlipHelperFn)(uint32_t* outLocation, uint32_t blip);
typedef uint64_t (*FindBlipPackedHelperFn)(uint32_t blip);
static FindBlipHelperFn g_origFindBlipHelper = nullptr;
static FindBlipPackedHelperFn g_origFindBlipPackedHelper = nullptr;
static uint32_t g_cardNameLabel = 0;
static uint32_t g_cardDescLabel = 0;
static char g_cardOrigTitle[512] = {};
static char g_cardOrigDesc[512] = {};
static char g_cardOrigSaved = 0;
static volatile LONG g_cardLabelsOurs = 0;

static int sideIndexForBlipId(uint32_t blip) {
    if (!blip) return -1;
    for (int i = 0; i < kSideMissionCount; ++i) {
        if (g_sideBlips[i] != 0 && uint32_t(g_sideBlips[i]) == blip) return i;
    }
    return -1;
}

static void cardShowFor(int idx) {
    if (!pTextLabelSet || !g_cardNameLabel || !g_cardDescLabel || idx < 0 || idx >= kSideMissionCount) return;
    const SideMission& m = kSideMissions[idx];
    pTextLabelSet(g_cardNameLabel, m.name ? m.name : "");
    pTextLabelSet(g_cardDescLabel, sideMissionDesc(m.name));
    InterlockedExchange(&g_cardLabelsOurs, 1);
}

static void cardRestore() {
    if (InterlockedExchange(&g_cardLabelsOurs, 0) == 0) return;
    if (pTextLabelClear) {
        if (g_cardNameLabel) pTextLabelClear(g_cardNameLabel);
        if (g_cardDescLabel) pTextLabelClear(g_cardDescLabel);
    } else if (pTextLabelSet && g_cardOrigSaved) {
        if (g_cardNameLabel) pTextLabelSet(g_cardNameLabel, g_cardOrigTitle);
        if (g_cardDescLabel) pTextLabelSet(g_cardDescLabel, g_cardOrigDesc);
    }
}

static void __fastcall detourFindBlipHelper(uint32_t* outLocation, uint32_t blip) {
    if (outLocation) {
        const int idx = sideIndexForBlipId(blip);
        if (idx >= 0 && g_cardNameLabel && g_cardDescLabel) {
            cardShowFor(idx);
            *outLocation = kCardLocation;
            return;
        }
    }
    cardRestore();
    if (g_origFindBlipHelper) g_origFindBlipHelper(outLocation, blip);
}

static uint64_t __fastcall detourFindBlipPackedHelper(uint32_t blip) {
    const int idx = sideIndexForBlipId(blip);
    if (idx >= 0 && g_cardNameLabel && g_cardDescLabel) {
        cardShowFor(idx);
        return uint64_t(kCardLocation);  // high half = index 0
    }
    cardRestore();
    return g_origFindBlipPackedHelper ? g_origFindBlipPackedHelper(blip) : 0;
}

static bool g_cardHooksInit = false;

static void cardHooksInit() {
    if (g_cardHooksInit) return;
    g_cardHooksInit = true;
    const HMODULE vh = GetModuleHandleW(L"ViceHook.dll");
    if (!vh) return;
    uint32_t buf[8] = {};
    bool ok = false;
    __try {
        ok = vh::invoke<bool>(0xBA435D08165B8026ull, int(kCardLocation), 0,
                              uint64_t(reinterpret_cast<uintptr_t>(buf)));
    } __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
    if (ok) { g_cardNameLabel = buf[4]; g_cardDescLabel = buf[5]; }
    if (pTextLabelGet) {
        if (g_cardNameLabel) pTextLabelGet(g_cardNameLabel, g_cardOrigTitle, int(sizeof g_cardOrigTitle));
        if (g_cardDescLabel) pTextLabelGet(g_cardDescLabel, g_cardOrigDesc, int(sizeof g_cardOrigDesc));
        g_cardOrigSaved = 1;
    }
    fileLog("side-markers: card stand-in zone %08X ok=%d nameLabel=%08X descLabel=%08X",
            kCardLocation, ok ? 1 : 0, g_cardNameLabel, g_cardDescLabel);
    if (!g_cardNameLabel || !g_cardDescLabel) { fileLog("side-markers: no zone display info, card hooks off"); return; }
    using HookInstallFn = int (*)(HMODULE, void*, void*, void**, const void*, int);
    const auto hookInstall = reinterpret_cast<HookInstallFn>(GetProcAddress(vh, "hookInstall"));
    if (!hookInstall) { fileLog("side-markers: hookInstall unavailable"); return; }
    const uintptr_t base = reinterpret_cast<uintptr_t>(getGameBase());
    if (!base) { fileLog("side-markers: no game base"); return; }
    void* tA = reinterpret_cast<void*>(base + kFindBlipHelperRva);
    void* tB = reinterpret_cast<void*>(base + kFindBlipPackedHelperRva);
    unsigned char expA[6] = {0x48, 0x83, 0xEC, 0x28, 0x4C, 0x8D};
    unsigned char expB[6] = {0x56, 0x57, 0x48, 0x83, 0xEC, 0x28};
    const int hA = hookInstall(g_self, tA, reinterpret_cast<void*>(&detourFindBlipHelper),
                               reinterpret_cast<void**>(&g_origFindBlipHelper), expA, 6);
    const int hB = hookInstall(g_self, tB, reinterpret_cast<void*>(&detourFindBlipPackedHelper),
                               reinterpret_cast<void**>(&g_origFindBlipPackedHelper), expB, 6);
    fileLog("side-markers: card helpers hooked location=%d (orig=%p) packed=%d (orig=%p)", hA,
            reinterpret_cast<void*>(g_origFindBlipHelper), hB,
            reinterpret_cast<void*>(g_origFindBlipPackedHelper));
}

// ---------------------------------------------------------------------------
// In-game config window (drawn by ViceHook's overlay; opened with the config hotkey)
// ---------------------------------------------------------------------------
static volatile LONG g_cfgMenuReq = 0;
static bool g_cfgMenuOpen = false;
static int g_cfgMenuSel = 0;  // 0 = master side markers switch, 1.. = mission groups
static int g_cfgOwner = 0;

typedef int (*InputOwnerPushFn)(HMODULE module, const char* name, uint32_t block);
typedef BOOL (*InputOwnerPopFn)(int id);
typedef void (*VhKeyboardHandler)(DWORD key, WORD repeats, BYTE scanCode, BOOL isExtended, BOOL isWithAlt,
                                  BOOL wasDownBefore, BOOL isUpNow);
typedef void (*KbRegisterFn)(VhKeyboardHandler handler);
typedef void (*KbUnregisterFn)(VhKeyboardHandler handler);
static InputOwnerPushFn pInputOwnerPush = nullptr;
static InputOwnerPopFn pInputOwnerPop = nullptr;
static KbRegisterFn pKbRegister = nullptr;
static KbUnregisterFn pKbUnregister = nullptr;

#ifndef VK_GAMEPAD_A
#define VK_GAMEPAD_A 0xC3
#define VK_GAMEPAD_B 0xC4
#define VK_GAMEPAD_DPAD_UP 0xCB
#define VK_GAMEPAD_DPAD_DOWN 0xCC
#define VK_GAMEPAD_DPAD_LEFT 0xCD
#define VK_GAMEPAD_DPAD_RIGHT 0xCE
#endif

static void cfgOpen() {
    if (g_cfgMenuOpen) return;
    buildMissionGroups();
    g_cfgMenuOpen = true;
    if (g_cfgMenuSel < 0 || g_cfgMenuSel > g_missionGroupCount) g_cfgMenuSel = 1;
    if (pInputOwnerPush) g_cfgOwner = pInputOwnerPush(g_self, "SideMissionMarkers config", 0x1u | 0x2u);
}

static void cfgClose() {
    if (!g_cfgMenuOpen) return;
    g_cfgMenuOpen = false;
    if (pInputOwnerPop && g_cfgOwner) pInputOwnerPop(g_cfgOwner);
    g_cfgOwner = 0;
}

static void cfgCycle(int delta) {
    if (!g_cfgMenuOpen) return;
    if (g_cfgMenuSel == 0) {
        g_cfg.sideMarkers = !g_cfg.sideMarkers;
        saveConfig();
        InterlockedExchange(&g_sideDirty, 1);
        fileLog("side-markers: config side markers = %s", g_cfg.sideMarkers ? "on" : "off");
        return;
    }
    const int g = g_cfgMenuSel - 1;
    if (g < 0 || g >= g_missionGroupCount) return;
    MissionGroup& mg = g_missionGroups[g];
    const int n = sideShowOptionCount(g);
    if (n <= 0) return;
    int idx = sideShowIndexOf(g, mg.show);
    idx = (idx + delta) % n;
    if (idx < 0) idx += n;
    mg.show = sideShowOptionAt(g, idx);
    saveSideShow();
    InterlockedExchange(&g_sideDirty, 1);
    char lbl[32];
    sideShowLabel(mg.show, lbl, sizeof lbl);
    fileLog("side-markers: config show[%02d] %s = %s", g, mg.name, lbl);
}

static void cfgKeyHandler(DWORD key, WORD repeats, BYTE scanCode, BOOL isExtended, BOOL isWithAlt,
                          BOOL wasDownBefore, BOOL isUpNow) {
    (void)repeats; (void)scanCode; (void)isExtended; (void)isWithAlt; (void)wasDownBefore;
    if (!g_cfgMenuOpen || isUpNow) return;
    const int total = g_missionGroupCount + 1;
    if (key == VK_UP || key == 'W' || key == VK_GAMEPAD_DPAD_UP) {
        g_cfgMenuSel = (g_cfgMenuSel - 1 + total) % total;
    } else if (key == VK_DOWN || key == 'S' || key == VK_GAMEPAD_DPAD_DOWN) {
        g_cfgMenuSel = (g_cfgMenuSel + 1) % total;
    } else if (key == VK_LEFT || key == 'A' || key == VK_GAMEPAD_DPAD_LEFT) {
        cfgCycle(-1);
    } else if (key == VK_RIGHT || key == 'D' || key == VK_GAMEPAD_DPAD_RIGHT || key == VK_RETURN ||
               key == VK_SPACE || key == VK_GAMEPAD_A) {
        cfgCycle(1);
    } else if (key == VK_ESCAPE || key == VK_BACK || key == VK_GAMEPAD_B) {
        cfgClose();
    }
}

static void shortMissionName(const char* name, char* out, size_t cap) {
    size_t n = 0;
    if (name) {
        while (*name && *name != '(' && n + 1 < cap) out[n++] = *name++;
    }
    while (n > 0 && out[n - 1] == ' ') --n;
    out[n] = 0;
}

static void drawConfigMenu() {
    if (!g_cfgMenuOpen) return;
    const float x = 0.20f, y = 0.065f, w = 0.60f, h = 0.87f;
    drawRect(x, y, w, h, 0x0A0D16F2u);
    drawRect(x, y, w, 0.005f, 0xF04C9AFFu);
    drawText("SIDE MISSION MARKERS - CONFIG", x + 0.022f, y + 0.018f, 0.026f, 0xFFFFFFFFu, 0);
    drawText("Up/Down: select    Left/Right: change    Esc/B: close", x + 0.022f, y + 0.058f, 0.016f,
             0xB8C0D0FFu, 0);
    float ry = y + 0.096f;
    const float rowH = 0.042f;
    const float valX = x + 0.345f;
    {
        const bool sel = g_cfgMenuSel == 0;
        drawRect(x + 0.012f, ry, w - 0.024f, rowH - 0.004f, sel ? 0x4A2038F0u : 0x131826C8u);
        drawText("Side mission markers", x + 0.026f, ry + 0.008f, 0.021f, sel ? 0xFFFFFFFFu : 0xD0D5E0FFu, 0);
        char val[32];
        snprintf(val, sizeof val, "%s%s%s", sel ? "< " : "", g_cfg.sideMarkers ? "ON" : "OFF", sel ? " >" : "");
        drawText(val, valX, ry + 0.008f, 0.021f, 0xF58BB9FFu, 0);
        ry += rowH;
    }
    for (int g = 0; g < g_missionGroupCount; ++g) {
        const MissionGroup& mg = g_missionGroups[g];
        const bool sel = g_cfgMenuSel == g + 1;
        drawRect(x + 0.012f, ry, w - 0.024f, rowH - 0.004f, sel ? 0x4A2038F0u : 0x131826C8u);
        char nm[64];
        shortMissionName(mg.name, nm, sizeof nm);
        char label[96];
        snprintf(label, sizeof label, "%2d. %s", g + 1, nm);
        drawText(label, x + 0.026f, ry + 0.009f, 0.018f, sel ? 0xFFFFFFFFu : 0xD0D5E0FFu, 0);
        char lbl[32], val[64];
        sideShowLabel(mg.show, lbl, sizeof lbl);
        snprintf(val, sizeof val, "%s%s%s", sel ? "< " : "Show: ", lbl, sel ? " >" : "");
        drawText(val, valX, ry + 0.009f, 0.018f, 0xF58BB9FFu, 0);
        ry += rowH;
    }
    drawText("Closest = nearest to you   All = every trigger   None = hidden   1..N = only that trigger", x + 0.022f,
             y + h - 0.034f, 0.014f, 0xA8B0C0FFu, 0);
}

// ---------------------------------------------------------------------------
// Hotkeys and main loop
// ---------------------------------------------------------------------------
static bool pressedOnce(int vk) {
    static bool prev[256] = {};
    if (vk < 0 || vk > 255) return false;
    const bool now = (GetAsyncKeyState(vk) & 0x8000) != 0;
    const bool edge = now && !prev[vk];
    prev[vk] = now;
    return edge;
}

static bool comboHotkey(int vk) {
    const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
    if (!ctrl || !alt) return false;
    return pressedOnce(vk);
}

static void mainLoop() {
    fileLog("--- Side Mission Markers attached (build %u) ---", getGameVersion());
    for (;;) {
        if (comboHotkey(g_cfg.sideVk)) {
            g_cfg.sideMarkers = !g_cfg.sideMarkers;
            saveConfig();
            InterlockedExchange(&g_sideDirty, 1);
            notice("Side mission markers: %s", g_cfg.sideMarkers ? "ON" : "OFF");
        }
        if (comboHotkey(g_cfg.configVk)) InterlockedExchange(&g_cfgMenuReq, 1);

        const bool ready = getGameBase() != nullptr && getGameVersion() == kGameBuild;
        if (ready) {
            cardHooksInit();
            if (!g_langDetected) detectLanguage();
            if (InterlockedExchange(&g_cfgMenuReq, 0)) {
                if (g_cfgMenuOpen) cfgClose();
                else cfgOpen();
            }
            const bool inGame = PLAYER::PLAYER_PED_ID().valid();
            if (inGame) {
                if (g_cfg.sideMarkers && !g_sideSpawned) addSideBlips();
                else if (!g_cfg.sideMarkers && g_sideSpawned) removeSideBlips();
                if (g_cfg.sideMarkers && g_sideSpawned) {
                    if (InterlockedExchange(&g_sideDirty, 0)) applySideVisibility(true);
                    syncSideMarkerSprites();
                    refreshSideBlips();
                } else if (!g_cfg.sideMarkers) {
                    InterlockedExchange(&g_sideDirty, 0);
                }
            }
        }
        drawConfigMenu();
        WAIT(16);
    }
}

// ---------------------------------------------------------------------------
// Module
// ---------------------------------------------------------------------------
static void initPaths() {
    if (!g_self) return;
    GetModuleFileNameA(g_self, g_dir, MAX_PATH);
    char* slash = strrchr(g_dir, '\\');
    if (slash) slash[1] = 0;
    snprintf(g_ini, sizeof g_ini, "%sSideMissionMarkers.ini", g_dir);
    snprintf(g_log, sizeof g_log, "%sSideMissionMarkers.log", g_dir);
}

static void onPluginUnload() {
    if (g_cfgMenuOpen) cfgClose();
    if (pKbUnregister) pKbUnregister(cfgKeyHandler);
    cardRestore();
    removeSideBlips();
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        static LONG once = 0;
        if (InterlockedExchange(&once, 1) != 0) return TRUE;
        DisableThreadLibraryCalls(module);
        g_self = module;
        initPaths();
        loadConfig();
        fileLog("--- Side Mission Markers load: game %u base %p hook %u.%u.%u ---", getGameVersion(), getGameBase(),
                (getHookVersion() >> 16) & 0xFF, (getHookVersion() >> 8) & 0xFF, getHookVersion() & 0xFF);
        using UnloadRegFn = void (*)(HMODULE, void (*)());
        const HMODULE vh = GetModuleHandleW(L"ViceHook.dll");
        const auto regUnload = vh ? reinterpret_cast<UnloadRegFn>(GetProcAddress(vh, "unloadHandlerRegister")) : nullptr;
        if (regUnload) regUnload(module, onPluginUnload);
        if (vh) {
            pMarkerAdd = reinterpret_cast<MarkerAddFn>(GetProcAddress(vh, "mapMarkerAdd"));
            pMarkerRemove = reinterpret_cast<MarkerRemoveFn>(GetProcAddress(vh, "mapMarkerRemove"));
            pMarkerSprite = reinterpret_cast<MarkerSpriteFn>(GetProcAddress(vh, "mapMarkerSprite"));
            pMarkerColour = reinterpret_cast<MarkerColourFn>(GetProcAddress(vh, "mapMarkerColour"));
            pMarkerName = reinterpret_cast<MarkerNameFn>(GetProcAddress(vh, "mapMarkerName"));
            pMarkerInfo = reinterpret_cast<MarkerInfoFn>(GetProcAddress(vh, "mapMarkerInfo"));
            pTextLabelSet = reinterpret_cast<TextLabelSetFn>(GetProcAddress(vh, "textLabelSet"));
            pTextLabelGet = reinterpret_cast<TextLabelGetFn>(GetProcAddress(vh, "textLabelGet"));
            pTextLabelClear = reinterpret_cast<TextLabelClearFn>(GetProcAddress(vh, "textLabelClear"));
            pInputOwnerPush = reinterpret_cast<InputOwnerPushFn>(GetProcAddress(vh, "inputOwnerPush"));
            pInputOwnerPop = reinterpret_cast<InputOwnerPopFn>(GetProcAddress(vh, "inputOwnerPop"));
            pKbRegister = reinterpret_cast<KbRegisterFn>(GetProcAddress(vh, "keyboardHandlerRegister"));
            pKbUnregister = reinterpret_cast<KbUnregisterFn>(GetProcAddress(vh, "keyboardHandlerUnregister"));
        }
        fileLog("side-markers: api markers=%d/%d/%d/%d/%d/%d labels=%d/%d/%d input=%d kb=%d",
                pMarkerAdd ? 1 : 0, pMarkerRemove ? 1 : 0, pMarkerSprite ? 1 : 0, pMarkerColour ? 1 : 0,
                pMarkerName ? 1 : 0, pMarkerInfo ? 1 : 0, pTextLabelSet ? 1 : 0, pTextLabelGet ? 1 : 0,
                pTextLabelClear ? 1 : 0, pInputOwnerPush && pInputOwnerPop ? 1 : 0, pKbRegister ? 1 : 0);
        if (pKbRegister) pKbRegister(cfgKeyHandler);
        scriptRegister(module, mainLoop);
    } else if (reason == DLL_PROCESS_DETACH) {
        scriptUnregister(module);
    }
    return TRUE;
}
