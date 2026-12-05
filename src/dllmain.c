/* winmm.dll proxy entry point: forward winmm, then add force feedback to WC3W.EXE. */
#include "ffb.h"

BOOL wp_load_real_winmm(void);

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        if (!wp_load_real_winmm()) {
            MessageBoxA(NULL, "wc3w_ffb: could not load the system winmm.dll", "WC3 force feedback", MB_ICONERROR);
            return FALSE;
        }
        config_load(inst);
        log_open(inst);
        logf_("wc3w_ffb 1.1 loaded");
        int game = hooks_detect_game();
        if (game != GAME_NONE && g_cfg.enabled) {
            logf_("game: Wing Commander III (WC3W.EXE)");
            int n = hooks_install(game);
            logf_("%d hook groups installed", n);
        }
        if (game != GAME_NONE)
            logf_("%d visual patches installed", visual_patches_install(game));
        if (game == GAME_NONE) {
            logf_("host is not WC3W.EXE (Kilrathi Saga); hooks not installed");
        }
        ffb_start(inst, game != GAME_NONE);
    } else if (reason == DLL_PROCESS_DETACH) {
        ffb_stop();
    }
    return TRUE;
}
