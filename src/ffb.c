/*
 * Force feedback engine: the game thread queues events; a worker thread mixes them
 * into rumble (XInput motors / DirectInput periodic effects) and directional jolts
 * (DirectInput constant force), and talks to the devices.
 */
#define INITGUID
#include "ffb.h"
#include <dinput.h>
#include <xinput.h>
#include <math.h>
#include <string.h>
#include <stdio.h>

HWND *g_hwnd_ptr;
static int s_in_game;          /* hooks installed into WC3W.EXE */
static HWND s_test_hwnd;       /* window used by the self test */

/* ------------------------------------------------------------------ event queue */
#define QSIZE 64
static FfbEvent s_q[QSIZE];
static int s_qhead, s_qtail;
static CRITICAL_SECTION s_qcs;
static volatile LONG s_heartbeat;       /* GetTickCount of last flight frame */
static volatile LONG s_ab_milli;        /* afterburner 0..1000 */
static volatile LONG s_running;
static HANDLE s_thread;   /* worker; not joined (DllMain can't wait) */
static HMODULE s_self;

void ffb_push_event(EventType t, float strength, int dir, float raw)
{
    if (!s_running) return;
    EnterCriticalSection(&s_qcs);
    int next = (s_qhead + 1) % QSIZE;
    if (next != s_qtail) {
        FfbEvent *e = &s_q[s_qhead];
        e->type = t; e->strength = strength; e->dir = dir; e->raw = raw;
        s_qhead = next;
    }
    LeaveCriticalSection(&s_qcs);
}

static char s_ship_name[9];

static volatile LONG s_cloak;           /* CLOAK_* */

void ffb_flight_heartbeat(float ab, const char *ship, int cloak)
{
    InterlockedExchange(&s_cloak, cloak);
    if (ship && strncmp(ship, s_ship_name, 8) != 0) {
        EnterCriticalSection(&s_qcs);
        lstrcpynA(s_ship_name, ship, sizeof s_ship_name);
        LeaveCriticalSection(&s_qcs);
    }
    InterlockedExchange(&s_heartbeat, (LONG)GetTickCount());
    InterlockedExchange(&s_ab_milli, (LONG)(ab * 1000.0f));
}

static int pop_event(FfbEvent *out)
{
    int ok = 0;
    EnterCriticalSection(&s_qcs);
    if (s_qtail != s_qhead) { *out = s_q[s_qtail]; s_qtail = (s_qtail + 1) % QSIZE; ok = 1; }
    LeaveCriticalSection(&s_qcs);
    return ok;
}

/* ------------------------------------------------------------------ mixer */
typedef struct { DWORD start, dur; float low, high; } Pulse;
#define MAXPULSE 32
static Pulse s_pulses[MAXPULSE];

static void add_pulse(float low, float high, DWORD dur_ms)
{
    DWORD now = GetTickCount();
    int slot = 0; DWORD oldest_left = 0xFFFFFFFF;
    for (int i = 0; i < MAXPULSE; i++) {
        DWORD el = now - s_pulses[i].start;
        if (s_pulses[i].dur == 0 || el >= s_pulses[i].dur) { slot = i; break; }
        DWORD left = s_pulses[i].dur - el;
        if (left < oldest_left) { oldest_left = left; slot = i; }
    }
    s_pulses[slot].start = now; s_pulses[slot].dur = dur_ms;
    s_pulses[slot].low = low; s_pulses[slot].high = high;
}

static void mix_pulses(float *low, float *high)
{
    DWORD now = GetTickCount();
    float l = 0, h = 0;
    for (int i = 0; i < MAXPULSE; i++) {
        Pulse *p = &s_pulses[i];
        if (p->dur == 0) continue;
        DWORD el = now - p->start;
        if (el >= p->dur) { p->dur = 0; continue; }
        float t = (float)el / (float)p->dur;
        float env = t < 0.1f ? 1.0f : 1.0f - (t - 0.1f) / 0.9f;   /* short hold, linear fade */
        l += p->low * env;
        h += p->high * env;
    }
    *low = l; *high = h;
}

static void clear_pulses(void) { memset(s_pulses, 0, sizeof s_pulses); }

static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

/* ------------------------------------------------------------------ XInput */
typedef DWORD (WINAPI *XInputGetStateFn)(DWORD, XINPUT_STATE *);
typedef DWORD (WINAPI *XInputSetStateFn)(DWORD, XINPUT_VIBRATION *);
static XInputGetStateFn pXInputGetState;
static XInputSetStateFn pXInputSetState;
static int s_xpad = -1;
static DWORD s_xpad_scan;
static WORD s_xl = 0xFFFF, s_xh = 0xFFFF;
static DWORD s_xlast_send;

static void xinput_init(void)
{
    const char *dlls[] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
    for (int i = 0; i < 3 && !pXInputSetState; i++) {
        HMODULE h = LoadLibraryA(dlls[i]);
        if (!h) continue;
        pXInputGetState = (XInputGetStateFn)GetProcAddress(h, "XInputGetState");
        pXInputSetState = (XInputSetStateFn)GetProcAddress(h, "XInputSetState");
        if (pXInputSetState) logf_("XInput: using %s", dlls[i]);
    }
}

static void xinput_scan(void)
{
    if (!pXInputGetState) return;
    DWORD now = GetTickCount();
    if (s_xpad >= 0 && now - s_xpad_scan < 2000) return;
    s_xpad_scan = now;
    XINPUT_STATE st;
    int found = -1;
    if (g_cfg.xinput_pad >= 0) {
        if (pXInputGetState(g_cfg.xinput_pad, &st) == ERROR_SUCCESS) found = g_cfg.xinput_pad;
    } else {
        for (int i = 0; i < 4 && found < 0; i++)
            if (pXInputGetState(i, &st) == ERROR_SUCCESS) found = i;
    }
    if (found != s_xpad) {
        if (found >= 0) logf_("XInput: controller %d connected", found);
        else if (s_xpad >= 0) logf_("XInput: controller %d disconnected", s_xpad);
        s_xpad = found;
        s_xl = s_xh = 0xFFFF;
    }
}

static void xinput_out(float low, float high)
{
    if (!pXInputSetState || s_xpad < 0) return;
    WORD l = (WORD)(clamp01(low) * 65535.0f), h = (WORD)(clamp01(high) * 65535.0f);
    DWORD now = GetTickCount();
    if (abs((int)l - s_xl) < 600 && abs((int)h - s_xh) < 600 && now - s_xlast_send < 500) return;
    XINPUT_VIBRATION v = { l, h };
    if (pXInputSetState(s_xpad, &v) != ERROR_SUCCESS) { s_xpad = -1; return; }
    s_xl = l; s_xh = h; s_xlast_send = now;
}

/* ------------------------------------------------------------------ DirectInput */
typedef HRESULT (WINAPI *DI8CreateFn)(HINSTANCE, DWORD, REFIID, LPVOID *, LPUNKNOWN);
static IDirectInput8A *s_di;
static IDirectInputDevice8A *s_dev;
static IDirectInputEffect *s_eff_jolt, *s_eff_low, *s_eff_high, *s_eff_spring, *s_eff_damper;
static float s_cur_spring = -1, s_cur_damper = -1;   /* applied 0..100, -1 = unknown */
static int s_ff_axes;
static DWORD s_di_retry;
static LONG s_dl = -1, s_dh = -1;

typedef struct { LONG x, y, z, rz; BYTE buttons[32]; } JoyData;
static DIOBJECTDATAFORMAT s_objfmt[36];
static DIDATAFORMAT s_datafmt;

static void build_datafmt(void)
{
    const GUID *axes[4] = { &GUID_XAxis, &GUID_YAxis, &GUID_ZAxis, &GUID_RzAxis };
    for (int i = 0; i < 4; i++) {
        s_objfmt[i].pguid = axes[i];
        s_objfmt[i].dwOfs = i * 4;
        s_objfmt[i].dwType = DIDFT_AXIS | DIDFT_ANYINSTANCE | DIDFT_OPTIONAL;
        s_objfmt[i].dwFlags = 0;
    }
    for (int i = 0; i < 32; i++) {
        s_objfmt[4 + i].pguid = NULL;
        s_objfmt[4 + i].dwOfs = 16 + i;
        s_objfmt[4 + i].dwType = DIDFT_BUTTON | DIDFT_ANYINSTANCE | DIDFT_OPTIONAL;
        s_objfmt[4 + i].dwFlags = 0;
    }
    s_datafmt.dwSize = sizeof(DIDATAFORMAT);
    s_datafmt.dwObjSize = sizeof(DIOBJECTDATAFORMAT);
    s_datafmt.dwFlags = DIDF_ABSAXIS;
    s_datafmt.dwDataSize = sizeof(JoyData);
    s_datafmt.dwNumObjs = 36;
    s_datafmt.rgodf = s_objfmt;
}

typedef struct { GUID guid; char name[MAX_PATH]; int found; } DevPick;

static int is_xinput_device(IDirectInputDevice8A *dev, const char *name)
{
    DIPROPGUIDANDPATH gp;
    gp.diph.dwSize = sizeof gp; gp.diph.dwHeaderSize = sizeof(DIPROPHEADER);
    gp.diph.dwObj = 0; gp.diph.dwHow = DIPH_DEVICE;
    if (SUCCEEDED(IDirectInputDevice8_GetProperty(dev, DIPROP_GUIDANDPATH, &gp.diph))) {
        if (wcsstr(gp.wszPath, L"IG_") || wcsstr(gp.wszPath, L"ig_")) return 1;
    }
    char lower[MAX_PATH];
    lstrcpynA(lower, name, MAX_PATH);
    CharLowerA(lower);
    return strstr(lower, "xbox") || strstr(lower, "xinput") || strstr(lower, "x-box");
}

static BOOL CALLBACK enum_dev_cb(LPCDIDEVICEINSTANCEA inst, LPVOID ctx)
{
    DevPick *pick = (DevPick *)ctx;
    logf_("DirectInput: force feedback device '%s'", inst->tszProductName);
    if (pick->found) return DIENUM_CONTINUE;
    if (g_cfg.dinput_device[0]) {
        char a[MAX_PATH], b[128];
        lstrcpynA(a, inst->tszProductName, MAX_PATH); CharLowerA(a);
        lstrcpynA(b, g_cfg.dinput_device, 128); CharLowerA(b);
        if (!strstr(a, b)) return DIENUM_CONTINUE;
    } else if (g_cfg.mode == MODE_AUTO && s_xpad >= 0) {
        /* Avoid driving the same pad twice: skip XInput pads, they get XInput rumble. */
        IDirectInputDevice8A *tmp;
        if (SUCCEEDED(IDirectInput8_CreateDevice(s_di, &inst->guidInstance, &tmp, NULL))) {
            int x = is_xinput_device(tmp, inst->tszProductName);
            IDirectInputDevice8_Release(tmp);
            if (x) { logf_("  (XInput pad, skipped)"); return DIENUM_CONTINUE; }
        }
    }
    pick->guid = inst->guidInstance;
    lstrcpynA(pick->name, inst->tszProductName, MAX_PATH);
    pick->found = 1;
    return DIENUM_CONTINUE;
}

static BOOL CALLBACK enum_axes_cb(LPCDIDEVICEOBJECTINSTANCEA obj, LPVOID ctx)
{
    (void)obj;
    if (((DWORD)obj->dwFlags & DIDOI_FFACTUATOR) != 0) (*(int *)ctx)++;
    return DIENUM_CONTINUE;
}

static void di_release(void)
{
    IDirectInputEffect **effs[5] = { &s_eff_jolt, &s_eff_low, &s_eff_high, &s_eff_spring, &s_eff_damper };
    s_cur_spring = s_cur_damper = -1;
    for (int i = 0; i < 5; i++)
        if (*effs[i]) { IDirectInputEffect_Stop(*effs[i]); IDirectInputEffect_Release(*effs[i]); *effs[i] = NULL; }
    if (s_dev) { IDirectInputDevice8_Unacquire(s_dev); IDirectInputDevice8_Release(s_dev); s_dev = NULL; }
    s_dl = s_dh = -1;
}

static DWORD s_axes_ofs[2] = { 0, 4 };   /* X, Y offsets in our data format (== DIJOFS_X/Y) */

static IDirectInputEffect *make_periodic(int axis, DWORD period_us)
{
    DIPERIODIC per = { 0, 0, 0, period_us };
    LONG dir[2] = { axis == 0 ? 1 : 0, axis == 1 ? 1 : 0 };
    DIEFFECT e;
    memset(&e, 0, sizeof e);
    e.dwSize = sizeof e;
    e.dwFlags = DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS;
    e.dwDuration = INFINITE;
    e.dwGain = DI_FFNOMINALMAX;
    e.dwTriggerButton = DIEB_NOTRIGGER;
    e.cAxes = s_ff_axes;
    e.rgdwAxes = s_axes_ofs;
    e.rglDirection = dir;
    if (s_ff_axes == 1) dir[0] = 1;
    e.cbTypeSpecificParams = sizeof per;
    e.lpvTypeSpecificParams = &per;
    IDirectInputEffect *eff = NULL;
    HRESULT hr = IDirectInputDevice8_CreateEffect(s_dev, &GUID_Sine, &e, &eff, NULL);
    if (FAILED(hr)) { logf_("DirectInput: sine effect failed (0x%08lX)", hr); return NULL; }
    IDirectInputEffect_Start(eff, INFINITE, 0);
    return eff;
}

/* Spring (centering stiffness) or damper (resistance to movement), coefficient set later. */
static void fill_condition(DICONDITION *cond, LONG k)
{
    for (int i = 0; i < 2; i++) {
        cond[i].lOffset = 0;
        cond[i].lPositiveCoefficient = k; cond[i].lNegativeCoefficient = k;
        cond[i].dwPositiveSaturation = DI_FFNOMINALMAX; cond[i].dwNegativeSaturation = DI_FFNOMINALMAX;
        cond[i].lDeadBand = 0;
    }
}

static IDirectInputEffect *make_condition(const GUID *type, const char *what)
{
    DICONDITION cond[2];
    fill_condition(cond, 0);
    LONG dir[2] = { 0, 0 };
    DIEFFECT e;
    memset(&e, 0, sizeof e);
    e.dwSize = sizeof e;
    e.dwFlags = DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS;
    e.dwDuration = INFINITE; e.dwGain = DI_FFNOMINALMAX; e.dwTriggerButton = DIEB_NOTRIGGER;
    e.cAxes = s_ff_axes; e.rgdwAxes = s_axes_ofs; e.rglDirection = dir;
    e.cbTypeSpecificParams = sizeof(DICONDITION) * s_ff_axes; e.lpvTypeSpecificParams = cond;
    IDirectInputEffect *eff = NULL;
    HRESULT hr = IDirectInputDevice8_CreateEffect(s_dev, type, &e, &eff, NULL);
    if (FAILED(hr)) { logf_("DirectInput: %s effect failed (0x%08lX)", what, hr); return NULL; }
    IDirectInputEffect_Start(eff, 1, 0);
    return eff;
}

static void di_init(void)
{
    if (s_dev || g_cfg.mode == MODE_XINPUT || g_cfg.mode == MODE_NONE) return;
    DWORD now = GetTickCount();
    if (s_di_retry && now - s_di_retry < 5000) return;
    s_di_retry = now;
    HWND hwnd = (s_in_game && g_hwnd_ptr) ? *g_hwnd_ptr : s_test_hwnd;
    if (!hwnd) return;

    if (!s_di) {
        HMODULE h = LoadLibraryA("dinput8.dll");
        DI8CreateFn create = h ? (DI8CreateFn)GetProcAddress(h, "DirectInput8Create") : NULL;
        if (!create || FAILED(create((HINSTANCE)s_self, DIRECTINPUT_VERSION, &IID_IDirectInput8A, (void **)&s_di, NULL))) {
            logf_("DirectInput: unavailable");
            s_di_retry = 0xFFFFFFFF;   /* stop trying */
            return;
        }
        build_datafmt();
    }

    DevPick pick; memset(&pick, 0, sizeof pick);
    IDirectInput8_EnumDevices(s_di, DI8DEVCLASS_GAMECTRL, enum_dev_cb, &pick, DIEDFL_ATTACHEDONLY | DIEDFL_FORCEFEEDBACK);
    if (!pick.found) return;

    if (FAILED(IDirectInput8_CreateDevice(s_di, &pick.guid, &s_dev, NULL))) { s_dev = NULL; return; }
    HRESULT hr;
    if (FAILED(hr = IDirectInputDevice8_SetDataFormat(s_dev, &s_datafmt)) ||
        FAILED(hr = IDirectInputDevice8_SetCooperativeLevel(s_dev, hwnd, DISCL_EXCLUSIVE | DISCL_BACKGROUND))) {
        logf_("DirectInput: setup of '%s' failed (0x%08lX)", pick.name, hr);
        di_release();
        return;
    }
    s_ff_axes = 0;
    IDirectInputDevice8_EnumObjects(s_dev, enum_axes_cb, &s_ff_axes, DIDFT_AXIS);
    if (s_ff_axes > 2) s_ff_axes = 2;
    if (s_ff_axes < 1) s_ff_axes = 1;

    if (g_cfg.di_disable_autocenter || g_cfg.stiffness_enabled) {
        DIPROPDWORD p;
        p.diph.dwSize = sizeof p; p.diph.dwHeaderSize = sizeof(DIPROPHEADER);
        p.diph.dwObj = 0; p.diph.dwHow = DIPH_DEVICE; p.dwData = DIPROPAUTOCENTER_OFF;
        IDirectInputDevice8_SetProperty(s_dev, DIPROP_AUTOCENTER, &p.diph);
    }
    if (FAILED(hr = IDirectInputDevice8_Acquire(s_dev))) {
        logf_("DirectInput: acquire of '%s' failed (0x%08lX)", pick.name, hr);
        di_release();
        return;
    }
    IDirectInputDevice8_SendForceFeedbackCommand(s_dev, DISFFC_RESET);
    IDirectInputDevice8_SendForceFeedbackCommand(s_dev, DISFFC_SETACTUATORSON);

    /* Directional jolt: constant force, parameters set per event. */
    {
        DICONSTANTFORCE cf = { 0 };
        LONG dir[2] = { 0, -1 };
        DIEFFECT e;
        memset(&e, 0, sizeof e);
        e.dwSize = sizeof e;
        e.dwFlags = DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS;
        e.dwDuration = 100000;
        e.dwGain = DI_FFNOMINALMAX;
        e.dwTriggerButton = DIEB_NOTRIGGER;
        e.cAxes = s_ff_axes; e.rgdwAxes = s_axes_ofs; e.rglDirection = dir;
        if (s_ff_axes == 1) dir[0] = 1;
        e.cbTypeSpecificParams = sizeof cf; e.lpvTypeSpecificParams = &cf;
        if (FAILED(hr = IDirectInputDevice8_CreateEffect(s_dev, &GUID_ConstantForce, &e, &s_eff_jolt, NULL))) {
            logf_("DirectInput: constant force effect failed (0x%08lX)", hr);
            s_eff_jolt = NULL;
        }
    }
    s_eff_low = make_periodic(1, 70000);    /* ~14 Hz, heavy */
    s_eff_high = make_periodic(0, 25000);   /* 40 Hz, buzzy */

    if (g_cfg.stiffness_enabled) {
        s_eff_spring = make_condition(&GUID_Spring, "spring");
        s_eff_damper = make_condition(&GUID_Damper, "damper");
    }
    logf_("DirectInput: using '%s' (%d force feedback axes)", pick.name, s_ff_axes);
}

static int s_di_errs;
static void di_check(HRESULT hr)
{
    if (s_di_errs < 20) { s_di_errs++; logf_("DirectInput: effect update failed (0x%08lX)", hr); }
    if (hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED || hr == DIERR_NOTEXCLUSIVEACQUIRED) {
        if (SUCCEEDED(IDirectInputDevice8_Acquire(s_dev))) {
            if (s_eff_low) IDirectInputEffect_Start(s_eff_low, INFINITE, 0);
            if (s_eff_high) IDirectInputEffect_Start(s_eff_high, INFINITE, 0);
            if (s_eff_spring) IDirectInputEffect_Start(s_eff_spring, 1, 0);
            if (s_eff_damper) IDirectInputEffect_Start(s_eff_damper, 1, 0);
            s_dl = s_dh = -1;
        }
    } else if (hr == DIERR_UNPLUGGED) {
        logf_("DirectInput: device unplugged");
        di_release();
    }
}

static void di_set_periodic(IDirectInputEffect *eff, LONG mag, LONG *last)
{
    if (!eff || labs(mag - *last) < 150) return;
    DIPERIODIC per;
    DIEFFECT e;
    memset(&e, 0, sizeof e);
    e.dwSize = sizeof e;
    e.cbTypeSpecificParams = sizeof per;
    e.lpvTypeSpecificParams = &per;
    if (FAILED(IDirectInputEffect_GetParameters(eff, &e, DIEP_TYPESPECIFICPARAMS))) per.dwPeriod = 50000;
    per.dwMagnitude = (DWORD)mag; per.lOffset = 0; per.dwPhase = 0;
    HRESULT hr = IDirectInputEffect_SetParameters(eff, &e, DIEP_TYPESPECIFICPARAMS);
    if (FAILED(hr)) di_check(hr); else *last = mag;
}

static void di_out(float low, float high)
{
    if (!s_dev) return;
    float g = g_cfg.di_rumble_gain;
    di_set_periodic(s_eff_low, (LONG)(clamp01(low * g) * DI_FFNOMINALMAX), &s_dl);
    di_set_periodic(s_eff_high, (LONG)(clamp01(high * g) * DI_FFNOMINALMAX), &s_dh);
}

static void di_set_condition(IDirectInputEffect *eff, float value)
{
    if (!eff) return;
    DICONDITION cond[2];
    fill_condition(cond, (LONG)(value * 100.0f));
    DIEFFECT e;
    memset(&e, 0, sizeof e);
    e.dwSize = sizeof e;
    e.cbTypeSpecificParams = sizeof(DICONDITION) * s_ff_axes;
    e.lpvTypeSpecificParams = cond;
    HRESULT hr = IDirectInputEffect_SetParameters(eff, &e, DIEP_TYPESPECIFICPARAMS);
    if (FAILED(hr)) di_check(hr);
}

/* Glide spring/damper toward the target (full range in about half a second). */
static void di_stiffness(int spring, int damper)
{
    if (!s_dev || (!s_eff_spring && !s_eff_damper)) return;
    const float step = 2.0f;
    float *cur[2] = { &s_cur_spring, &s_cur_damper };
    float tgt[2] = { (float)spring, (float)damper };
    IDirectInputEffect *eff[2] = { s_eff_spring, s_eff_damper };
    for (int i = 0; i < 2; i++) {
        float c = *cur[i];
        if (c == tgt[i]) continue;
        if (c < 0) c = tgt[i];
        else if (c < tgt[i]) c = c + step > tgt[i] ? tgt[i] : c + step;
        else c = c - step < tgt[i] ? tgt[i] : c - step;
        *cur[i] = c;
        di_set_condition(eff[i], c);
    }
}

static void di_jolt(int dir, float strength, DWORD dur_ms)
{
    if (!s_dev || !s_eff_jolt || strength <= 0) return;
    LONG d[2];
    switch (dir) {   /* direction the force comes FROM (DirectInput convention) */
    case DIR_FRONT: d[0] = 0;  d[1] = -1; break;
    case DIR_REAR:  d[0] = 0;  d[1] = 1;  break;
    case DIR_LEFT:  d[0] = -1; d[1] = 0;  break;
    case DIR_RIGHT: d[0] = 1;  d[1] = 0;  break;
    default:        d[0] = (GetTickCount() & 1) ? 1 : -1; d[1] = -1; break;
    }
    if (s_ff_axes == 1) {
        if (d[0] == 0) d[0] = (GetTickCount() & 1) ? 1 : -1;   /* wheel: lateral kick only */
        d[1] = 0;
    }
    DICONSTANTFORCE cf = { (LONG)(clamp01(strength * g_cfg.di_jolt_gain) * DI_FFNOMINALMAX) };
    DIENVELOPE env = { sizeof(DIENVELOPE), DI_FFNOMINALMAX, 0, 0, dur_ms * 600 };
    DIEFFECT e;
    memset(&e, 0, sizeof e);
    e.dwSize = sizeof e;
    e.dwFlags = DIEFF_CARTESIAN | DIEFF_OBJECTOFFSETS;
    e.dwDuration = dur_ms * 1000;
    e.dwGain = DI_FFNOMINALMAX;
    e.dwTriggerButton = DIEB_NOTRIGGER;
    e.cAxes = s_ff_axes; e.rgdwAxes = s_axes_ofs; e.rglDirection = d;
    e.lpEnvelope = &env;
    e.cbTypeSpecificParams = sizeof cf; e.lpvTypeSpecificParams = &cf;
    HRESULT hr = IDirectInputEffect_SetParameters(s_eff_jolt, &e,
        DIEP_DIRECTION | DIEP_DURATION | DIEP_ENVELOPE | DIEP_TYPESPECIFICPARAMS | DIEP_START);
    if (FAILED(hr)) di_check(hr);
}

/* ------------------------------------------------------------------ event -> effect */
static const char *ev_name(EventType t)
{
    switch (t) {
    case EV_GUN_FIRE: return "gun fire";
    case EV_MISSILE_LAUNCH: return "missile launch";
    case EV_SHIELD_HIT: return "shield hit";
    case EV_ARMOR_HIT: return "armour hit";
    case EV_HULL_HIT: return "hull hit";
    case EV_EXPLOSION: return "explosion";
    case EV_PLAYER_DEATH: return "player death";
    case EV_EJECT: return "eject";
    case EV_TEST_DIR: return "test jolt";
    }
    return "?";
}

static void handle_event(const FfbEvent *e)
{
    float s = e->strength * g_cfg.master_gain;
    switch (e->type) {
    case EV_GUN_FIRE:
        s *= g_cfg.gun_fire;
        add_pulse(0.10f * s, 0.45f * s, 60);
        di_jolt(DIR_FRONT, 0.35f * s, 40);
        break;
    case EV_MISSILE_LAUNCH:
        s *= g_cfg.missile_launch;
        add_pulse(0.60f * s, 0.30f * s, 220);
        di_jolt(e->dir, 0.60f * s, 120);
        break;
    case EV_SHIELD_HIT:
        s *= g_cfg.shield_hit;
        add_pulse(0.25f * s, 0.70f * s, 160);
        di_jolt(e->dir, 0.55f * s, 90);
        break;
    case EV_ARMOR_HIT:
        s *= g_cfg.armor_hit;
        add_pulse(0.85f * s, 0.45f * s, 280);
        di_jolt(e->dir, 0.90f * s, 150);
        break;
    case EV_HULL_HIT:
        s *= g_cfg.hull_hit;
        add_pulse(1.00f * s, 0.50f * s, 380);
        di_jolt(e->dir, 1.00f * s, 180);
        break;
    case EV_EXPLOSION:
        s *= g_cfg.explosion;
        add_pulse(0.90f * s, 0.30f * s, 450);
        di_jolt(DIR_NONE, 0.50f * s, 200);
        break;
    case EV_PLAYER_DEATH:
        s *= g_cfg.player_death;
        add_pulse(1.00f * s, 1.00f * s, 1600);
        di_jolt(DIR_NONE, 1.00f * s, 600);
        break;
    case EV_EJECT:
        s *= g_cfg.eject;
        add_pulse(0.80f * s, 0.25f * s, 700);
        di_jolt(DIR_REAR, 0.80f * s, 250);
        break;
    case EV_TEST_DIR:
        add_pulse(0.3f * s, 0.3f * s, 200);
        di_jolt(e->dir, s, 200);
        break;
    }
    LOG("event %-14s strength=%.2f dir=%d raw=%.1f", ev_name(e->type), e->strength, e->dir, e->raw);
}

/* ------------------------------------------------------------------ worker */
static DWORD s_self_test_until;

static DWORD WINAPI worker(LPVOID arg)
{
    (void)arg;
    if (g_cfg.mode != MODE_DINPUT && g_cfg.mode != MODE_NONE) xinput_init();
    int was_flying = 0;
    char stiff_ship[9] = "?";
    int last_cloak = CLOAK_NONE;
    DWORD cloak_t0 = 0;
    int stiff_spring = -1, stiff_damper = 0;
    while (s_running) {
        if (g_cfg.mode != MODE_DINPUT && g_cfg.mode != MODE_NONE) xinput_scan();
        di_init();

        DWORD now = GetTickCount();
        int flying = (now - (DWORD)s_heartbeat) < 250 || now < s_self_test_until;
        if (flying != was_flying) {
            LOG(flying ? "flight started" : "flight stopped");
            if (!flying) clear_pulses();
            was_flying = flying;
        }

        /* Per-ship stick stiffness; DEFAULT outside flight. */
        char ship[9];
        EnterCriticalSection(&s_qcs);
        lstrcpynA(ship, flying ? s_ship_name : "", sizeof ship);
        LeaveCriticalSection(&s_qcs);
        if (strcmp(ship, stiff_ship) != 0 || stiff_spring < 0) {
            const char *key;
            config_stiffness(ship[0] ? ship : NULL, &stiff_spring, &stiff_damper, &key);
            lstrcpynA(stiff_ship, ship, sizeof stiff_ship);
            if (g_cfg.stiffness_enabled)
                logf_("stiffness: %s%s%s -> spring %d, damper %d", ship[0] ? ship : "not flying",
                      ship[0] ? " as " : "", ship[0] ? key : "", stiff_spring, stiff_damper);
        }
        di_stiffness(stiff_spring, stiff_damper);

        FfbEvent e;
        while (pop_event(&e)) if (flying || e.type == EV_PLAYER_DEATH) handle_event(&e);

        float low, high;
        mix_pulses(&low, &high);
        if (flying) {
            float ab = (float)s_ab_milli / 1000.0f * g_cfg.afterburner * g_cfg.master_gain;
            low += 0.30f * ab;
            high += 0.12f * ab;

            /* Cloak engaging/disengaging: light pulsing, ~2.5 pulses a second. */
            int cloak = (int)s_cloak;
            if (cloak != last_cloak) {
                LOG(cloak == CLOAK_ENGAGING ? "cloak engaging" : cloak == CLOAK_DISENGAGING ? "cloak disengaging" : "cloak transition done");
                last_cloak = cloak;
                cloak_t0 = now;
            }
            if (cloak != CLOAK_NONE) {
                float t = (float)(now - cloak_t0) / 1000.0f;
                float p = 0.5f - 0.5f * cosf(2.0f * 3.14159265f * 2.5f * t);
                float a = p * p * g_cfg.cloak * g_cfg.master_gain;
                low += 0.35f * a;
                high += 0.15f * a;
            }
        } else {
            last_cloak = CLOAK_NONE;
        }
        low = clamp01(low); high = clamp01(high);

        int use_x = g_cfg.mode == MODE_XINPUT || g_cfg.mode == MODE_BOTH || (g_cfg.mode == MODE_AUTO);
        if (use_x) xinput_out(low, high);
        di_out(low, high);
        Sleep(10);
    }
    xinput_out(0, 0);
    if (s_dev) { di_out(0, 0); di_release(); }
    return 0;
}

void ffb_start(HMODULE self, int in_game)
{
    s_self = self;
    s_in_game = in_game;
    InitializeCriticalSection(&s_qcs);
    if (!g_cfg.enabled || g_cfg.mode == MODE_NONE) { logf_("force feedback disabled in ini"); return; }
    s_running = 1;
    s_thread = CreateThread(NULL, 0, worker, NULL, 0, NULL);
}

void ffb_stop(void)
{
    if (!s_running) return;
    s_running = 0;
    /* Can't wait on the thread from DllMain(PROCESS_DETACH); stop motors directly. */
    if (pXInputSetState && s_xpad >= 0) { XINPUT_VIBRATION v = { 0, 0 }; pXInputSetState(s_xpad, &v); }
}

/* Exported test entry: rundll32-style or called by ffb_test.exe. Plays every effect once. */
void WINAPI WC3FFB_SelfTest(HWND hwnd, HINSTANCE hinst, LPSTR cmd, int show)
{
    (void)hinst; (void)cmd; (void)show;
    s_test_hwnd = hwnd ? hwnd : GetConsoleWindow();
    if (!s_test_hwnd) s_test_hwnd = GetDesktopWindow();
    s_di_retry = 0;
    Sleep(300);   /* let the worker find devices */
    s_self_test_until = GetTickCount() + 15000;
    struct { EventType t; int dir; float s; const char *what; } seq[] = {
        { EV_GUN_FIRE, DIR_FRONT, 1, "guns" }, { EV_GUN_FIRE, DIR_FRONT, 1, NULL },
        { EV_GUN_FIRE, DIR_FRONT, 1, NULL }, { EV_GUN_FIRE, DIR_FRONT, 1, NULL },
        { EV_MISSILE_LAUNCH, DIR_LEFT, 1, "missile" },
        { EV_SHIELD_HIT, DIR_FRONT, 0.6f, "shield hit front" },
        { EV_SHIELD_HIT, DIR_LEFT, 0.6f, "shield hit left" },
        { EV_SHIELD_HIT, DIR_RIGHT, 0.6f, "shield hit right" },
        { EV_SHIELD_HIT, DIR_REAR, 0.6f, "shield hit rear" },
        { EV_ARMOR_HIT, DIR_FRONT, 0.8f, "armour hit" },
        { EV_HULL_HIT, DIR_FRONT, 1, "hull hit" },
        { EV_EXPLOSION, DIR_NONE, 0.8f, "explosion" },
        { EV_PLAYER_DEATH, DIR_NONE, 1, "death" },
    };
    for (size_t i = 0; i < sizeof seq / sizeof seq[0]; i++) {
        if (seq[i].what) { printf("  %s\n", seq[i].what); fflush(stdout); }
        ffb_push_event(seq[i].t, seq[i].s, seq[i].dir, 0);
        Sleep(seq[i].t == EV_GUN_FIRE ? 90 : 900);
    }
    printf("  afterburner\n"); fflush(stdout);
    for (int i = 0; i <= 100; i++) { ffb_flight_heartbeat(i < 50 ? i / 50.0f : 1.0f, "", 0); Sleep(20); }
    for (int i = 0; i < 50; i++) { ffb_flight_heartbeat(0, "", 0); Sleep(20); }
    printf("  cloak engaging, then disengaging\n"); fflush(stdout);
    for (int i = 0; i < 100; i++) { ffb_flight_heartbeat(0, "", CLOAK_ENGAGING); Sleep(20); }
    for (int i = 0; i < 25; i++) { ffb_flight_heartbeat(0, "", CLOAK_NONE); Sleep(20); }
    for (int i = 0; i < 100; i++) { ffb_flight_heartbeat(0, "", CLOAK_DISENGAGING); Sleep(20); }
    for (int i = 0; i < 25; i++) { ffb_flight_heartbeat(0, "", CLOAK_NONE); Sleep(20); }
    if (g_cfg.stiffness_enabled) {
        const char *ships[] = { "ARROW", "EXCAL", "HELLCAT", "TBOLT", "IMPERA" };
        for (int k = 0; k < 5; k++) {
            printf("  stiffness: %s\n", ships[k]); fflush(stdout);
            s_self_test_until = GetTickCount() + 15000;
            for (int i = 0; i < 100; i++) { ffb_flight_heartbeat(0, ships[k], 0); Sleep(20); }
        }
    }
}
