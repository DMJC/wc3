/* wc3w_ffb.ini loading and the log file. */
#include "ffb.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

FfbConfig g_cfg;
static char s_ini[MAX_PATH];
static FILE *s_log;
static CRITICAL_SECTION s_log_cs;

static void module_dir_file(HMODULE self, const char *name, char *out)
{
    GetModuleFileNameA(self, out, MAX_PATH);
    char *slash = strrchr(out, '\\');
    if (!slash) slash = strrchr(out, '/');
    if (slash) slash[1] = 0; else out[0] = 0;
    strncat(out, name, MAX_PATH - strlen(out) - 1);
}

static float pct(const char *sec, const char *key, int def)
{
    return (float)GetPrivateProfileIntA(sec, key, def, s_ini) / 100.0f;
}

static int parse_dir(const char *s)
{
    if (!_strnicmp(s, "front", 5)) return DIR_FRONT;
    if (!_strnicmp(s, "right", 5)) return DIR_RIGHT;
    if (!_strnicmp(s, "rear", 4) || !_strnicmp(s, "back", 4)) return DIR_REAR;
    if (!_strnicmp(s, "left", 4)) return DIR_LEFT;
    return DIR_NONE;
}

void config_load(HMODULE self)
{
    char buf[256];
    module_dir_file(self, "wc3w_ffb.ini", s_ini);

    g_cfg.enabled = GetPrivateProfileIntA("MAIN", "ENABLED", 1, s_ini);
    GetPrivateProfileStringA("MAIN", "MODE", "auto", buf, sizeof buf, s_ini);
    g_cfg.mode = !_stricmp(buf, "xinput") ? MODE_XINPUT
               : !_stricmp(buf, "dinput") ? MODE_DINPUT
               : !_stricmp(buf, "both")   ? MODE_BOTH
               : !_stricmp(buf, "none")   ? MODE_NONE : MODE_AUTO;
    g_cfg.xinput_pad = GetPrivateProfileIntA("MAIN", "XINPUT_PAD", -1, s_ini);
    GetPrivateProfileStringA("MAIN", "DINPUT_DEVICE", "", g_cfg.dinput_device, sizeof g_cfg.dinput_device, s_ini);
    g_cfg.master_gain = pct("MAIN", "MASTER_GAIN", 100);
    g_cfg.log = GetPrivateProfileIntA("MAIN", "LOG_EVENTS", 0, s_ini);

    g_cfg.gun_fire       = pct("EFFECTS", "GUN_FIRE", 160);
    g_cfg.missile_launch = pct("EFFECTS", "MISSILE_LAUNCH", 70);
    g_cfg.shield_hit     = pct("EFFECTS", "SHIELD_HIT", 70);
    g_cfg.armor_hit      = pct("EFFECTS", "ARMOR_HIT", 100);
    g_cfg.hull_hit       = pct("EFFECTS", "HULL_HIT", 100);
    g_cfg.explosion      = pct("EFFECTS", "EXPLOSION", 80);
    g_cfg.player_death   = pct("EFFECTS", "PLAYER_DEATH", 100);
    g_cfg.eject          = pct("EFFECTS", "EJECT", 80);
    g_cfg.afterburner    = pct("EFFECTS", "AFTERBURNER", 105);
    g_cfg.cloak          = pct("EFFECTS", "CLOAK", 40);

    g_cfg.damage_full_scale = (float)GetPrivateProfileIntA("TUNING", "DAMAGE_FULL_SCALE", 100, s_ini);
    if (g_cfg.damage_full_scale < 1) g_cfg.damage_full_scale = 1;
    g_cfg.explosion_radius = (float)GetPrivateProfileIntA("TUNING", "EXPLOSION_RADIUS", 3000, s_ini);
    if (g_cfg.explosion_radius < 1) g_cfg.explosion_radius = 1;
    g_cfg.gun_min_interval_ms = GetPrivateProfileIntA("TUNING", "GUN_MIN_INTERVAL_MS", 40, s_ini);

    GetPrivateProfileStringA("TUNING", "SECTOR_DIRECTIONS", "front,right,rear,left", buf, sizeof buf, s_ini);
    const int defs[4] = { DIR_FRONT, DIR_RIGHT, DIR_REAR, DIR_LEFT };
    char *p = buf;
    for (int i = 0; i < 4; i++) {
        while (*p == ' ' || *p == ',') p++;
        int d = *p ? parse_dir(p) : DIR_NONE;
        g_cfg.sector_dir[i] = d != DIR_NONE ? d : defs[i];
        while (*p && *p != ',') p++;
    }

    g_cfg.di_jolt_gain          = pct("DINPUT", "JOLT_GAIN", 100);
    g_cfg.di_rumble_gain        = pct("DINPUT", "RUMBLE_GAIN", 100);
    g_cfg.di_disable_autocenter = GetPrivateProfileIntA("DINPUT", "DISABLE_AUTOCENTER", 0, s_ini);
    g_cfg.stiffness_enabled     = GetPrivateProfileIntA("STIFFNESS", "ENABLED", 1, s_ini);
    g_cfg.full_detail           = GetPrivateProfileIntA("VISUAL", "ALWAYS_FULL_DETAIL", 1, s_ini);
    g_cfg.hangars_open          = GetPrivateProfileIntA("VISUAL", "HANGARS_ALWAYS_OPEN", 1, s_ini);
    g_cfg.choice_bold           = GetPrivateProfileIntA("VISUAL", "CHOICE_TEXT_BOLD", 1, s_ini);
    if (g_cfg.choice_bold < 0) g_cfg.choice_bold = 0;
    if (g_cfg.choice_bold > 3) g_cfg.choice_bold = 3;
}

/* Player fighters by object-name prefix (variants such as HELLCAT2 or LONGBOW2 match too).
 * Names come from the ship/cockpit table at 0x451740 in WC3W.EXE (IMPERA = Longbow). */
static const struct { const char *prefix, *key; int spring, damper; } s_ships[] = {
    { "ARROW",    "ARROW",       20, 0  },
    { "EXCAL",    "EXCALIBUR",   40, 5  },
    { "HELLCAT",  "HELLCAT",     55, 10 },
    { "TBOLT",    "THUNDERBOLT", 70, 20 },
    { "IMPERA",   "LONGBOW",     85, 45 },
};

static void read_pair(const char *key, int *spring, int *damper)
{
    char buf[64];
    GetPrivateProfileStringA("STIFFNESS", key, "", buf, sizeof buf, s_ini);
    if (!buf[0]) return;
    int s, d;
    int n = sscanf(buf, "%d , %d", &s, &d);
    if (n >= 1) *spring = s;
    if (n >= 2) *damper = d;
}

void config_stiffness(const char *ship, int *spring, int *damper, const char **key)
{
    *spring = 45; *damper = 0; *key = "DEFAULT";
    read_pair("DEFAULT", spring, damper);
    if (ship && ship[0]) {
        int found = 0;
        for (size_t i = 0; i < sizeof s_ships / sizeof s_ships[0]; i++) {
            if (!_strnicmp(ship, s_ships[i].prefix, strlen(s_ships[i].prefix))) {
                *spring = s_ships[i].spring; *damper = s_ships[i].damper; *key = s_ships[i].key;
                found = 1;
                break;
            }
        }
        if (!found) *key = ship;   /* other ships: an ini key with their object name */
        read_pair(*key, spring, damper);
    }
    if (*spring < 0) *spring = 0;
    if (*spring > 100) *spring = 100;
    if (*damper < 0) *damper = 0;
    if (*damper > 100) *damper = 100;
}

void log_open(HMODULE self)
{
    char path[MAX_PATH];
    InitializeCriticalSection(&s_log_cs);
    module_dir_file(self, "wc3w_ffb.log", path);
    s_log = fopen(path, "w");
}

void logf_(const char *fmt, ...)
{
    if (!s_log) return;
    EnterCriticalSection(&s_log_cs);
    fprintf(s_log, "[%8lu] ", GetTickCount());
    va_list ap;
    va_start(ap, fmt);
    vfprintf(s_log, fmt, ap);
    va_end(ap);
    fputc('\n', s_log);
    fflush(s_log);
    LeaveCriticalSection(&s_log_cs);
}
