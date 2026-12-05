/* Wing Commander III force feedback - shared declarations. */
#pragma once
#include <windows.h>
#include <stdint.h>

/* ---------------------------------------------------------------- config */
typedef struct {
    int enabled;
    int mode;               /* MODE_* */
    int xinput_pad;         /* -1 = first connected */
    char dinput_device[128];/* substring of product name, empty = first FF device */
    float master_gain;
    int log;

    float gun_fire, missile_launch, shield_hit, armor_hit, hull_hit;
    float explosion, player_death, eject, afterburner, cloak;

    float damage_full_scale;
    float explosion_radius;
    int gun_min_interval_ms;
    int sector_dir[4];      /* DIR_* for shield sectors 0..3 */

    float di_jolt_gain, di_rumble_gain;
    int di_disable_autocenter;
    int full_detail;        /* [VISUAL] ALWAYS_FULL_DETAIL: every model always drawn at LVL0 */
    int hangars_open;       /* [VISUAL] HANGARS_ALWAYS_OPEN: never draw the polygons sealing landing bays */
    int choice_bold;        /* [VISUAL] CHOICE_TEXT_BOLD: extra pixels of thickness for conversation choices (0-3) */
    int stiffness_enabled;  /* per-ship spring/damper replaces the device's autocenter */
} FfbConfig;

enum { MODE_NONE = 0, MODE_AUTO, MODE_XINPUT, MODE_DINPUT, MODE_BOTH };
enum { DIR_NONE = 0, DIR_FRONT, DIR_RIGHT, DIR_REAR, DIR_LEFT };

extern FfbConfig g_cfg;
void config_load(HMODULE self);
/* Spring and damper strength (0..100) for a ship's object name; NULL = not flying. */
void config_stiffness(const char *ship, int *spring, int *damper, const char **key);

/* ---------------------------------------------------------------- log */
void log_open(HMODULE self);
void logf_(const char *fmt, ...);
#define LOG(...) do { if (g_cfg.log) logf_(__VA_ARGS__); } while (0)

/* ---------------------------------------------------------------- events */
typedef enum {
    EV_GUN_FIRE = 1,
    EV_MISSILE_LAUNCH,
    EV_SHIELD_HIT,
    EV_ARMOR_HIT,
    EV_HULL_HIT,
    EV_EXPLOSION,
    EV_PLAYER_DEATH,
    EV_EJECT,
    EV_TEST_DIR,
} EventType;

typedef struct {
    EventType type;
    float strength;     /* 0..1, already scaled by damage / distance */
    int dir;            /* DIR_* that the force comes from */
    float raw;          /* raw game value for the log (damage, distance, gun type) */
} FfbEvent;

void ffb_push_event(EventType t, float strength, int dir, float raw);
/* Called once per frame from the game thread while the player is flying. */
enum { CLOAK_NONE = 0, CLOAK_ENGAGING, CLOAK_DISENGAGING };
void ffb_flight_heartbeat(float afterburner01, const char *ship_name, int cloak_state);
void ffb_start(HMODULE self, int in_game);
void ffb_stop(void);

/* ---------------------------------------------------------------- hooks */
enum { GAME_NONE = 0, GAME_WC3 };
int hooks_detect_game(void);
int hooks_install(int game);   /* returns number of hook groups installed */
int visual_patches_install(int game);
int choice_text_install(int game);
extern HWND *g_hwnd_ptr;       /* where the game keeps its main window handle */

/* patch helpers (hooks.c) */
int patch_bytes(uintptr_t addr, const void *expect, const void *repl, size_t n, const char *what);
int patch_vtable(uintptr_t slot, uintptr_t expect_fn, void *new_fn, const char *what);
int patch_call(uintptr_t site, uintptr_t expect_target, void *new_fn, const char *what);
float damage_strength(int32_t dmg);
int sector_to_dir(int sector);
