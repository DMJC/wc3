/*
 * Bold conversation choices ([VISUAL] CHOICE_TEXT_BOLD).
 *
 * The game draws the two conversation choices in one thiscall routine of the choice object
 * (0x414AF0, `ret 8`). It calls the bitmap-font string routine
 *   cdecl draw_text(DRAW_BUFFER_MAIN *buf, int x, int y, font *font, char *text, uint8_t *pal)
 * (0x4753E1) with a 256-byte colour map inside the choice object: +0x170 for
 * the normal colour and +0x70 for the highlight. Each map turns
 * the glyph's ink index (0xFF) into the text colour and every other index into 0, so glyph cells
 * are drawn opaque. A map value of 0xFF is transparent.
 *
 * The Enhancement Patch replaces the three call sites in the choice routine with their own
 * functions, which still call draw_text through a pointer with the same arguments. So the patch
 * here hooks two function entries that they leave alone:
 *  - the choice routine's entry records its `this` (ecx) and then runs the original code;
 *  - draw_text, when the colour map lies in that object, draws the string normally and then
 *    again 1..N pixels to the right with the cell background made transparent (fake bold).
 * All other text (subtitles, menus, HUD) goes straight to the original routine.
 */
#include "ffb.h"

typedef void (__cdecl *DrawTextFn)(void *buf, int32_t x, int32_t y, void *font, const char *text, const uint8_t *pal);

static DrawTextFn s_orig_draw_text;    /* trampoline: the 5 displaced bytes + jmp back */
static uint8_t *volatile s_choice_obj; /* written by the entry stub */
static uint32_t s_pal_normal, s_pal_highlight;

static int pal_is_choice(const uint8_t *pal)
{
    uint8_t *obj = s_choice_obj;
    return obj && (pal == obj + s_pal_normal || pal == obj + s_pal_highlight);
}

static void __cdecl draw_text_hook(void *buf, int32_t x, int32_t y, void *font, const char *text, const uint8_t *pal)
{
    s_orig_draw_text(buf, x, y, font, text, pal);
    if (!pal || !text || !text[0] || !pal_is_choice(pal)) return;

    /* The cell background is the colour most entries map to (0); make it transparent so the
     * extra passes only add ink and don't wipe the pass before them. */
    unsigned count[256] = { 0 };
    for (int i = 0; i < 256; i++) count[pal[i]]++;
    int bg = 0;
    for (int i = 1; i < 256; i++) if (count[i] > count[bg]) bg = i;
    uint8_t ink_only[256];
    for (int i = 0; i < 256; i++) ink_only[i] = pal[i] == bg ? 0xFF : pal[i];

    for (int k = 1; k <= g_cfg.choice_bold; k++)
        s_orig_draw_text(buf, x + k, y, font, text, ink_only);
}

static uint8_t *alloc_exec(size_t n)
{
    return VirtualAlloc(NULL, n, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
}

static void put_jmp(uint8_t *at, uintptr_t to)
{
    int32_t rel = (int32_t)(to - ((uintptr_t)at + 5));
    at[0] = 0xE9;
    memcpy(at + 1, &rel, 4);
}

/* Replace the 5 bytes at `fn` (checked against `orig5`) with a jmp to `to`. */
static int hook_entry(uintptr_t fn, const uint8_t orig5[5], uintptr_t to, const char *what)
{
    uint8_t jmp[5] = { 0xE9 };
    int32_t rel = (int32_t)(to - (fn + 5));
    memcpy(jmp + 1, &rel, 4);
    return patch_bytes(fn, orig5, jmp, 5, what);
}

int choice_text_install(int game)
{
    uintptr_t choice_fn, text_fn;
    uint8_t choice_orig[5];
    static const uint8_t TEXT_ORIG[5] = { 0x55, 0x8B, 0xEC, 0x53, 0x56 };  /* push ebp; mov ebp,esp; push ebx; push esi */

    if (g_cfg.choice_bold <= 0) return 0;
    if (game == GAME_WC3) {
        static const uint8_t o[5] = { 0x83, 0xEC, 0x50, 0x56, 0x57 };      /* sub esp,0x50; push esi; push edi */
        choice_fn = 0x414AF0; text_fn = 0x4753E1;
        s_pal_normal = 0x170; s_pal_highlight = 0x70;
        memcpy(choice_orig, o, 5);
    } else {
        return 0;
    }
    if (memcmp((void *)choice_fn, choice_orig, 5) || memcmp((void *)text_fn, TEXT_ORIG, 5)) {
        logf_("choice text bold: unexpected bytes at %08X / %08X, skipped", (unsigned)choice_fn, (unsigned)text_fn);
        return 0;
    }

    uint8_t *mem = alloc_exec(64);
    if (!mem) return 0;

    /* draw_text trampoline: original prologue, then back into the routine. */
    uint8_t *tramp = mem;
    memcpy(tramp, TEXT_ORIG, 5);
    put_jmp(tramp + 5, text_fn + 5);
    s_orig_draw_text = (DrawTextFn)tramp;

    /* choice entry stub: mov [s_choice_obj],ecx; original 5 bytes; jmp back. */
    uint8_t *stub = mem + 16;
    uint32_t var = (uint32_t)(uintptr_t)&s_choice_obj;
    stub[0] = 0x89; stub[1] = 0x0D;
    memcpy(stub + 2, &var, 4);
    memcpy(stub + 6, choice_orig, 5);
    put_jmp(stub + 11, choice_fn + 5);
    FlushInstructionCache(GetCurrentProcess(), mem, 64);

    if (!hook_entry(text_fn, TEXT_ORIG, (uintptr_t)&draw_text_hook, "choice text: draw_text")) return 0;
    if (!hook_entry(choice_fn, choice_orig, (uintptr_t)stub, "choice text: choice routine")) {
        uint8_t cur[5];
        memcpy(cur, (void *)text_fn, 5);
        patch_bytes(text_fn, cur, TEXT_ORIG, 5, "choice text: undo draw_text");
        return 0;
    }
    logf_("choice text bold: +%d px", g_cfg.choice_bold);
    return 1;
}
