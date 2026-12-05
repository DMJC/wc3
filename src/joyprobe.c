/* Lists game controllers the way each input API sees them:
 * Windows.Gaming.Input (used by the Enhancement Patch), DirectInput 8 and winmm. */
#define INITGUID
#include <windows.h>
#include <roapi.h>
#include <winstring.h>
#include <dinput.h>
#include <stdio.h>

/* combase entry points, loaded at runtime (no import library needed). */
static HRESULT (WINAPI *pRoInitialize)(RO_INIT_TYPE);
static HRESULT (WINAPI *pRoGetActivationFactory)(HSTRING, REFIID, void **);
static HRESULT (WINAPI *pWindowsCreateString)(LPCWSTR, UINT32, HSTRING *);
static HRESULT (WINAPI *pWindowsDeleteString)(HSTRING);
static PCWSTR (WINAPI *pWindowsGetStringRawBuffer)(HSTRING, UINT32 *);
#define RoInitialize pRoInitialize
#define RoGetActivationFactory pRoGetActivationFactory
#define WindowsCreateString pWindowsCreateString
#define WindowsDeleteString pWindowsDeleteString
#define WindowsGetStringRawBuffer pWindowsGetStringRawBuffer

/* --- minimal WinRT ABI definitions (Windows.Gaming.Input) --- */
DEFINE_GUID(IID_IRawGameControllerStatics, 0xeb8d0792, 0xe95a, 0x4b19, 0xaf, 0xc7, 0x0a, 0x59, 0xf8, 0xbf, 0x75, 0x9e);
DEFINE_GUID(IID_IRawGameController, 0x7cad6d91, 0xa7e1, 0x4f71, 0x9a, 0x78, 0x33, 0xe9, 0xc5, 0xdf, 0xea, 0x62);
DEFINE_GUID(IID_IRawGameController2, 0x43c0c035, 0xbb73, 0x4756, 0xa7, 0x87, 0x3e, 0xd6, 0xbe, 0xa6, 0x17, 0xbd);
DEFINE_GUID(IID_IGamepadStatics, 0x8bbce529, 0xd49c, 0x39e9, 0x95, 0x60, 0xe4, 0x7d, 0xde, 0x96, 0xb7, 0xc8);

typedef struct Insp Insp;
typedef struct { /* IInspectable */
    HRESULT (WINAPI *QueryInterface)(Insp *, REFIID, void **);
    ULONG (WINAPI *AddRef)(Insp *);
    ULONG (WINAPI *Release)(Insp *);
    void *GetIids, *GetRuntimeClassName, *GetTrustLevel;
    void *m[16];
} InspVtbl;
struct Insp { InspVtbl *v; };

/* IRawGameControllerStatics: add/remove Added, add/remove Removed, get_RawGameControllers, FromGameController */
#define STATICS_GET_LIST 4
/* IGamepadStatics: add/remove Added, add/remove Removed, get_Gamepads */
#define GAMEPAD_GET_LIST 4
/* IVectorView<T>: GetAt, get_Size, IndexOf, GetMany */
typedef HRESULT (WINAPI *GetListFn)(Insp *, Insp **);
typedef HRESULT (WINAPI *GetAtFn)(Insp *, UINT32, Insp **);
typedef HRESULT (WINAPI *GetSizeFn)(Insp *, UINT32 *);
/* IRawGameController: get_AxisCount, get_ButtonCount, get_ForceFeedbackMotors, get_HardwareProductId,
   get_HardwareVendorId, get_SwitchCount, ... */
typedef HRESULT (WINAPI *GetI32Fn)(Insp *, INT32 *);
typedef HRESULT (WINAPI *GetU16Fn)(Insp *, UINT16 *);
typedef HRESULT (WINAPI *GetHstrFn)(Insp *, HSTRING *);

static Insp *factory(const wchar_t *cls, REFIID iid)
{
    HSTRING s; Insp *f = NULL;
    WindowsCreateString(cls, (UINT32)wcslen(cls), &s);
    HRESULT hr = RoGetActivationFactory(s, iid, (void **)&f);
    WindowsDeleteString(s);
    if (FAILED(hr)) { printf("  RoGetActivationFactory(%ls) failed 0x%08lX\n", cls, hr); return NULL; }
    return f;
}

static UINT32 list_size(Insp *list) { UINT32 n = 0; ((GetSizeFn)list->v->m[1])(list, &n); return n; }

static void wgi(void)
{
    printf("Windows.Gaming.Input:\n");
    Insp *rs = factory(L"Windows.Gaming.Input.RawGameController", &IID_IRawGameControllerStatics);
    Insp *gs = factory(L"Windows.Gaming.Input.Gamepad", &IID_IGamepadStatics);
    if (!rs) return;
    /* Devices can arrive a moment after startup; poll for a few seconds like a game would. */
    UINT32 n = 0;
    for (int t = 0; t < 30; t++) {
        Insp *list = NULL;
        if (SUCCEEDED(((GetListFn)rs->v->m[STATICS_GET_LIST])(rs, &list)) && list) {
            n = list_size(list);
            if (n || t == 29) {
                printf("  RawGameControllers: %u (after %d ms)\n", n, t * 100);
                for (UINT32 i = 0; i < n; i++) {
                    Insp *c = NULL, *rc = NULL, *rc2 = NULL;
                    ((GetAtFn)list->v->m[0])(list, i, &c);
                    if (!c) continue;
                    c->v->QueryInterface(c, &IID_IRawGameController, (void **)&rc);
                    c->v->QueryInterface(c, &IID_IRawGameController2, (void **)&rc2);
                    INT32 axes = -1, buttons = -1, sw = -1; UINT16 vid = 0, pid = 0;
                    if (rc) {
                        ((GetI32Fn)rc->v->m[0])(rc, &axes);
                        ((GetI32Fn)rc->v->m[1])(rc, &buttons);
                        ((GetU16Fn)rc->v->m[3])(rc, &pid);
                        ((GetU16Fn)rc->v->m[4])(rc, &vid);
                        ((GetI32Fn)rc->v->m[5])(rc, &sw);
                    }
                    char name[256] = "?";
                    if (rc2) {
                        HSTRING h = NULL;
                        /* IRawGameController2: get_SimpleHapticsControllers, get_NonRoamableId, get_DisplayName */
                        if (SUCCEEDED(((GetHstrFn)rc2->v->m[2])(rc2, &h)) && h) {
                            WideCharToMultiByte(CP_UTF8, 0, WindowsGetStringRawBuffer(h, NULL), -1, name, sizeof name, NULL, NULL);
                            WindowsDeleteString(h);
                        }
                    }
                    printf("   [%u] '%s' vid=%04X pid=%04X axes=%d buttons=%d switches=%d\n", i, name, vid, pid, axes, buttons, sw);
                    if (rc2) {
                        HSTRING id = NULL;
                        HRESULT hr = ((GetHstrFn)rc2->v->m[1])(rc2, &id);
                        printf("       NonRoamableId: hr=0x%08lX\n", hr);
                        if (id) WindowsDeleteString(id);
                    }
                    if (rc && sw > 0) {
                        INT32 kind = -1;
                        /* IRawGameController: ..., GetButtonLabel, GetCurrentReading, GetSwitchKind */
                        HRESULT hr = ((HRESULT (WINAPI *)(Insp *, INT32, INT32 *))rc->v->m[8])(rc, 0, &kind);
                        printf("       GetSwitchKind(0): hr=0x%08lX kind=%d\n", hr, kind);
                    }
                }
                list->v->Release(list);
                break;
            }
            list->v->Release(list);
        } else { printf("  get_RawGameControllers failed\n"); break; }
        Sleep(100);
    }
    if (gs) {
        Insp *list = NULL;
        if (SUCCEEDED(((GetListFn)gs->v->m[GAMEPAD_GET_LIST])(gs, &list)) && list) {
            printf("  Gamepads: %u\n", list_size(list));
            list->v->Release(list);
        }
    }
}

static BOOL CALLBACK di_cb(LPCDIDEVICEINSTANCEA d, LPVOID ctx)
{
    (void)ctx;
    printf("   '%s' type=0x%08lX\n", d->tszProductName, d->dwDevType);
    return DIENUM_CONTINUE;
}

static void dinput(void)
{
    printf("DirectInput 8 game controllers:\n");
    typedef HRESULT (WINAPI *CreateFn)(HINSTANCE, DWORD, REFIID, LPVOID *, LPUNKNOWN);
    HMODULE h = LoadLibraryA("dinput8.dll");
    CreateFn create = h ? (CreateFn)GetProcAddress(h, "DirectInput8Create") : NULL;
    IDirectInput8A *di = NULL;
    if (!create || FAILED(create(GetModuleHandleA(NULL), DIRECTINPUT_VERSION, &IID_IDirectInput8A, (void **)&di, NULL))) {
        printf("  unavailable\n"); return;
    }
    IDirectInput8_EnumDevices(di, DI8DEVCLASS_GAMECTRL, di_cb, NULL, DIEDFL_ATTACHEDONLY);
    IDirectInput8_Release(di);
}

static void winmm(void)
{
    typedef UINT (WINAPI *NumFn)(void);
    typedef MMRESULT (WINAPI *PosFn)(UINT, LPJOYINFOEX);
    HMODULE h = LoadLibraryA("winmm.dll");
    NumFn num = (NumFn)GetProcAddress(h, "joyGetNumDevs");
    PosFn pos = (PosFn)GetProcAddress(h, "joyGetPosEx");
    printf("winmm: joyGetNumDevs=%u, responding ids:", num ? num() : 0);
    for (UINT i = 0; i < 16 && pos; i++) {
        JOYINFOEX j = { sizeof j, JOY_RETURNALL };
        if (pos(i, &j) == JOYERR_NOERROR) printf(" %u", i);
    }
    printf("\n");
}

int main(void)
{
    HMODULE cb = LoadLibraryA("combase.dll");
    if (!cb) { printf("combase.dll missing\n"); return 1; }
    *(FARPROC *)&pRoInitialize = GetProcAddress(cb, "RoInitialize");
    *(FARPROC *)&pRoGetActivationFactory = GetProcAddress(cb, "RoGetActivationFactory");
    *(FARPROC *)&pWindowsCreateString = GetProcAddress(cb, "WindowsCreateString");
    *(FARPROC *)&pWindowsDeleteString = GetProcAddress(cb, "WindowsDeleteString");
    *(FARPROC *)&pWindowsGetStringRawBuffer = GetProcAddress(cb, "WindowsGetStringRawBuffer");
    RoInitialize(RO_INIT_MULTITHREADED);
    wgi();
    dinput();
    winmm();
    return 0;
}
