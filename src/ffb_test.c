/* Plays every force feedback effect once, without the game. Run from the game folder. */
#include <windows.h>
#include <stdio.h>

typedef void (WINAPI *SelfTestFn)(HWND, HINSTANCE, LPSTR, int);

int main(void)
{
    HMODULE h = LoadLibraryA(".\\winmm.dll");
    if (!h) { printf("could not load .\\winmm.dll (error %lu)\n", GetLastError()); return 1; }
    SelfTestFn test = (SelfTestFn)GetProcAddress(h, "WC3FFB_SelfTest");
    if (!test) { printf("winmm.dll here is not the wc3w_ffb proxy\n"); return 1; }
    /* Prove forwarding works: this goes through the proxy to the real winmm. */
    typedef UINT (WINAPI *JoyNumFn)(void);
    JoyNumFn joyGetNumDevs = (JoyNumFn)GetProcAddress(h, "joyGetNumDevs");
    printf("forwarded joyGetNumDevs() = %u\n", joyGetNumDevs ? joyGetNumDevs() : 0);
    printf("playing effects (see wc3w_ffb.log for the devices found):\n");
    test(NULL, NULL, NULL, 0);
    Sleep(500);
    printf("done\n");
    return 0;
}
