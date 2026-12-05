/*
 * Game hooks for WC3W.EXE (Kilrathi Saga / 30th Anniversary Edition,
 * SHA-256 1fffd184...cd91f, PE timestamp 0x32411A64).
 *
 * Every patch checks the original bytes first and is skipped if they differ, so a
 * different exe, or another mod that already changed the same spot, can't be corrupted.
 * None of these addresses is touched by the Enhancement Patch (wc3en.dll 0.14.x).
 *
 * Reverse-engineered layout (ship instance = object created by 0x469A40, vtable 0x49D568):
 *   +0x24  ship type template        (template+0x54 = afterburner ramp length)
 *   +0x28  position x,y,z (int, 24.8 fixed)
 *   +0xA0  shield instance           (vtable 0x49D128)
 *   +0xA4  damage instance           (vtable 0x49D208)
 *   +0xAC  afterburner ramp (0 .. template[0x54] << 8)
 * Shield instance: +4 owner ship, +0x20 shield[4], +0x40 armour[4] (sectors 0..3)
 * Damage instance: +4 owner ship
 * Gun (fired by 0x4431B0): +0x24 owner ship, byte +9 gun type
 * Missile hardpoint (fired by 0x45DBE0): +0x28 owner ship, +0x14 x offset (<0 = left)
 */
#include "ffb.h"
#include <math.h>

#define WC3_PLAYER_SHIP     (*(uint8_t **)0x4AB3C0)
#define WC3_IS_EJECTING     (*(volatile uint8_t *)0x4A2DA0)

#define RD32(p, off)  (*(int32_t *)((uint8_t *)(p) + (off)))
#define RDPTR(p, off) (*(uint8_t **)((uint8_t *)(p) + (off)))

/* ------------------------------------------------------------------ patch helpers */
int patch_bytes(uintptr_t addr, const void *expect, const void *repl, size_t n, const char *what)
{
    DWORD old;
    if (memcmp((void *)addr, expect, n) != 0) {
        logf_("hook '%s' @%08X: unexpected bytes, skipped", what, (unsigned)addr);
        return 0;
    }
    if (!VirtualProtect((void *)addr, n, PAGE_EXECUTE_READWRITE, &old)) {
        logf_("hook '%s' @%08X: VirtualProtect failed (%lu)", what, (unsigned)addr, GetLastError());
        return 0;
    }
    memcpy((void *)addr, repl, n);
    VirtualProtect((void *)addr, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void *)addr, n);
    logf_("hook '%s' @%08X installed", what, (unsigned)addr);
    return 1;
}

int patch_vtable(uintptr_t slot, uintptr_t expect_fn, void *new_fn, const char *what)
{
    uint32_t e = (uint32_t)expect_fn, r = (uint32_t)(uintptr_t)new_fn;
    return patch_bytes(slot, &e, &r, 4, what);
}

/* Re-point an E8 rel32 call at `site` from `expect_target` to `new_fn`. */
int patch_call(uintptr_t site, uintptr_t expect_target, void *new_fn, const char *what)
{
    uint8_t e[5], r[5];
    int32_t rel_e = (int32_t)(expect_target - (site + 5));
    int32_t rel_r = (int32_t)((uintptr_t)new_fn - (site + 5));
    e[0] = r[0] = 0xE8;
    memcpy(e + 1, &rel_e, 4);
    memcpy(r + 1, &rel_r, 4);
    return patch_bytes(site, e, r, 5, what);
}

/* ------------------------------------------------------------------ original functions */
typedef uint32_t (__attribute__((thiscall)) *ShieldHitFn)(void *self, int32_t *dir, int32_t dmg);
typedef uint32_t (__attribute__((thiscall)) *HullDamageFn)(void *self, int32_t section, int32_t amount);
typedef uint32_t (__attribute__((thiscall)) *ShipUpdateFn)(void *ship);
typedef uint32_t (__attribute__((thiscall)) *ExplodeFn)(void *self, void *obj, uint32_t arg2);
typedef void (__attribute__((fastcall)) *FireGunFn)(void *gun);
typedef void (__attribute__((fastcall)) *FireMissileFn)(void *hardpoint);

static const ShieldHitFn   orig_shield_hit   = (ShieldHitFn)0x4585A0;
static const HullDamageFn  orig_hull_damage  = (HullDamageFn)0x45BB30;
static const ShipUpdateFn  orig_ship_update  = (ShipUpdateFn)0x46AE10;
static const ExplodeFn     orig_explode      = (ExplodeFn)0x46D040;
static const FireGunFn     orig_fire_gun     = (FireGunFn)0x4431B0;
static const FireMissileFn orig_fire_missile = (FireMissileFn)0x45DBE0;

/* ------------------------------------------------------------------ helpers */
float damage_strength(int32_t dmg)
{
    if (dmg <= 0) return 0.0f;
    float s = 0.35f + 0.65f * ((float)dmg / g_cfg.damage_full_scale);
    return s > 1.0f ? 1.0f : s;
}

int sector_to_dir(int sector)
{
    return (sector >= 0 && sector < 4) ? g_cfg.sector_dir[sector] : DIR_NONE;
}

static DWORD s_last_hit_tick;
static int   s_last_hit_dir = DIR_FRONT;

/* ------------------------------------------------------------------ hooks */

/* Shield instance vtable slot 2: absorb a hit. Returns the damage left over after shield
 * and armour, which the game then passes to the damage instance. */
static uint32_t __attribute__((thiscall)) hk_shield_hit(void *self, int32_t *dir, int32_t dmg)
{
    uint8_t *owner = RDPTR(self, 4);
    if (owner == NULL || owner != WC3_PLAYER_SHIP)
        return orig_shield_hit(self, dir, dmg);

    int32_t sh[4], ar[4];
    memcpy(sh, (uint8_t *)self + 0x20, sizeof sh);
    memcpy(ar, (uint8_t *)self + 0x40, sizeof ar);

    uint32_t left = orig_shield_hit(self, dir, dmg);

    int sector = -1, shield_loss = 0, armour_loss = 0;
    for (int i = 0; i < 4; i++) {
        int32_t ds = sh[i] - RD32(self, 0x20 + 4 * i);
        int32_t da = ar[i] - RD32(self, 0x40 + 4 * i);
        if (ds > 0 || da > 0) { sector = i; shield_loss = ds; armour_loss = da; break; }
    }
    int d = sector_to_dir(sector);
    s_last_hit_tick = GetTickCount();
    if (d != DIR_NONE) s_last_hit_dir = d;

    float s = damage_strength(dmg);
    if (armour_loss > 0 || (int32_t)left > 0)
        ffb_push_event(EV_ARMOR_HIT, s, d, (float)dmg);
    else
        ffb_push_event(EV_SHIELD_HIT, s, d, (float)dmg);
    (void)shield_loss;
    return left;
}

/* Damage instance vtable slot 2: internal (hull/system) damage. Returns 1 if destroyed. */
static uint32_t __attribute__((thiscall)) hk_hull_damage(void *self, int32_t section, int32_t amount)
{
    uint32_t r = orig_hull_damage(self, section, amount);
    uint8_t *owner = RDPTR(self, 4);
    if (owner != NULL && owner == WC3_PLAYER_SHIP && amount > 0) {
        int d = (GetTickCount() - s_last_hit_tick < 100) ? s_last_hit_dir : DIR_NONE;
        ffb_push_event(EV_HULL_HIT, damage_strength(amount), d, (float)amount);
    }
    return r;
}

/* Ship vtable slot 2: per-frame update of each flying object. Used as the flight heartbeat. */
static uint8_t s_was_ejecting;
static uint32_t __attribute__((thiscall)) hk_ship_update(void *ship)
{
    uint32_t r = orig_ship_update(ship);
    uint8_t *player = WC3_PLAYER_SHIP;
    /* The update returns 0 when the object's death timer ran out and it was removed. */
    if (player != NULL && (uint8_t *)ship == player && (r & 0xFF) != 0) {
        float ab = 0.0f;
        uint8_t *tmpl = RDPTR(player, 0x24);
        if (tmpl) {
            int32_t max = RD32(tmpl, 0x54) << 8;
            int32_t cur = RD32(player, 0xAC);
            if (max > 0 && cur > 0) ab = (float)cur / (float)max;
            if (ab > 1.0f) ab = 1.0f;
        }
        uint8_t ej = WC3_IS_EJECTING;
        if (ej && !s_was_ejecting) ffb_push_event(EV_EJECT, 1.0f, DIR_REAR, 0);
        s_was_ejecting = ej;
        char name[9] = "";
        if (tmpl) {
            memcpy(name, tmpl + 0x2D, 8);   /* object name the template was loaded as */
            name[8] = 0;
        }
        /* Cloak (CLOK): +0xC6 set while a transition runs, +0xC5 = currently cloaked. */
        int cloak = CLOAK_NONE;
        if (*(player + 0xC6)) cloak = *(player + 0xC5) ? CLOAK_DISENGAGING : CLOAK_ENGAGING;
        ffb_flight_heartbeat(ab, name, cloak);
    }
    return r;
}

/* Explosion of any object (vtable method shared by many classes). */
static uint32_t __attribute__((thiscall)) hk_explode(void *self, void *obj, uint32_t arg2)
{
    uint8_t *player = WC3_PLAYER_SHIP;
    /* The original bails out immediately when this flag is set, so no explosion happens. */
    int will_explode = obj != NULL && (*((uint8_t *)self + 4) & 1) == 0;
    if (will_explode && player != NULL) {
        if ((uint8_t *)obj == player) {
            ffb_push_event(EV_PLAYER_DEATH, 1.0f, DIR_NONE, 0);
        } else {
            double dx = (double)RD32(obj, 0x28) - RD32(player, 0x28);
            double dy = (double)RD32(obj, 0x2C) - RD32(player, 0x2C);
            double dz = (double)RD32(obj, 0x30) - RD32(player, 0x30);
            double dist = sqrt(dx * dx + dy * dy + dz * dz) / 256.0;
            if (dist < g_cfg.explosion_radius) {
                double f = 1.0 - dist / g_cfg.explosion_radius;
                ffb_push_event(EV_EXPLOSION, (float)(f * f), DIR_NONE, (float)dist);
            }
        }
    }
    return orig_explode(self, obj, arg2);
}

static DWORD s_last_gun_tick;
static void __attribute__((fastcall)) hk_fire_gun(void *gun)
{
    orig_fire_gun(gun);
    if (RDPTR(gun, 0x24) == WC3_PLAYER_SHIP && WC3_PLAYER_SHIP != NULL) {
        DWORD now = GetTickCount();
        if (now - s_last_gun_tick >= (DWORD)g_cfg.gun_min_interval_ms) {
            s_last_gun_tick = now;
            ffb_push_event(EV_GUN_FIRE, 1.0f, DIR_FRONT, (float)*((uint8_t *)gun + 9));
        }
    }
}

static void __attribute__((fastcall)) hk_fire_missile(void *hp)
{
    uint8_t *owner = RDPTR(hp, 0x28);
    int left = RD32(hp, 0x14) < 0;
    orig_fire_missile(hp);
    if (owner != NULL && owner == WC3_PLAYER_SHIP)
        ffb_push_event(EV_MISSILE_LAUNCH, 1.0f, left ? DIR_LEFT : DIR_RIGHT, 0);
}

/* ------------------------------------------------------------------ install */
int hooks_detect_game(void)
{
    uint8_t *base = (uint8_t *)GetModuleHandleA(NULL);
    if ((uintptr_t)base != 0x400000) return GAME_NONE;
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS32 *nt = (IMAGE_NT_HEADERS32 *)(base + dos->e_lfanew);
    DWORD ts = nt->FileHeader.TimeDateStamp, size = nt->OptionalHeader.SizeOfImage;
    if (ts == 843155300u && size == 0xC5000) return GAME_WC3;   /* WC3W.EXE, Kilrathi Saga */
    return GAME_NONE;
}

int hooks_install(int game)
{
    if (game != GAME_WC3) return 0;
    g_hwnd_ptr = (HWND *)0x4A5AAC;
    int n = 0;
    n += patch_vtable(0x49D130, 0x4585A0, (void *)hk_shield_hit,   "shield hit");
    n += patch_vtable(0x49D210, 0x45BB30, (void *)hk_hull_damage,  "hull damage");
    n += patch_vtable(0x49D570, 0x46AE10, (void *)hk_ship_update,  "ship update");
    n += patch_call(0x40C67F, 0x4431B0, (void *)hk_fire_gun,     "gun fire");
    n += patch_call(0x40C72F, 0x45DBE0, (void *)hk_fire_missile, "missile launch");
    n += patch_call(0x40C7E0, 0x45DBE0, (void *)hk_fire_missile, "missile launch 2");

    /* The explode method is shared by many vtables; re-point every slot that holds it. */
    static const uintptr_t explode_slots[] = {
        0x49BE64, 0x49BF04, 0x49C6F4, 0x49C804, 0x49C84C, 0x49C894, 0x49C984,
        0x49CD9C, 0x49CE0C, 0x49CFA4, 0x49CFBC, 0x49CFD4, 0x49CFEC, 0x49D004,
        0x49D01C, 0x49D034, 0x49D04C, 0x49D064, 0x49D07C, 0x49D0AC,
    };
    int ex = 0;
    for (size_t i = 0; i < sizeof explode_slots / sizeof explode_slots[0]; i++)
        ex += patch_vtable(explode_slots[i], 0x46D040, (void *)hk_explode, "explode");
    logf_("explode hooks: %d/%u", ex, (unsigned)(sizeof explode_slots / sizeof explode_slots[0]));
    return n + (ex > 0);
}
