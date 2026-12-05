/*
 * Visual patches, independent of force feedback.
 *
 * Hangar caps: capital ships and bases seal each landing bay with polygons whose ATTR record
 * has byte 6 set (VICTORYX, KCARX, KDRED, BAB6X, ABASEFIX). The loader copies it into the face attribute
 * object (+0x0E byte). Both polygon draw routines skip such a face only while a
 * global "hangar open" flag is set (0x4A3C88); the object draw routine sets
 * that flag only when the camera passes a proximity test. NOP-ing the `je` that bypasses
 * the face check makes the caps always skipped, so the bays are always open.
 *
 * Full detail: models carry up to 8 detail levels (DETA/LVLn, switch distance at model+0x5C).
 * The level is chosen by a thiscall(model, distance) -> level routine (0x487AC0), clamped by the game's detail setting. Distant levels of the carriers
 * use their own unflagged cap polygons and have no bay interior, so the routine is replaced
 * with `xor eax,eax; ret 4`: every object always draws LVL0, which every model has.
 *
 * Hangar portals: the bay opening itself is a portal face. SUPR records (face index + model
 * name, e.g. VICTORYX face 441 -> VICTEST3) make the loader build a portal quad/tri instead of
 * a normal face. Its visibility routine either draws itself (a solid lid) or, when the camera
 * is close enough, draws the attached hangar model and hides itself. Two modes: a distance
 * threshold (attribute range >= 0) or a camera-in-volume test (< 0). Both are redirected to the
 * "draw the interior" block, so the bay is drawn from any direction, including inside it.
 */
#include "ffb.h"

static const uint8_t JE_0C[2] = { 0x74, 0x0C };
static const uint8_t NOP2[2]  = { 0x90, 0x90 };

static const uint8_t LVL0_RET[6] = { 0x31, 0xC0, 0xC2, 0x04, 0x00, 0x90 };  /* xor eax,eax; ret 4; nop */
static const uint8_t WC3_LOD[6]  = { 0x56, 0xB8, 0x08, 0x00, 0x00, 0x00 };  /* push esi; mov eax,8 */

int visual_patches_install(int game)
{
    int n = choice_text_install(game);
    if (g_cfg.full_detail) {
        if (game == GAME_WC3) n += patch_bytes(0x487AC0, WC3_LOD, LVL0_RET, 6, "always LVL0");
    }
    if (!g_cfg.hangars_open) return n;
    if (game == GAME_WC3) {
        /* Portal visibility (quad 0x43F800, tri 0x42BE..): the jge choosing distance vs volume mode
         * becomes a jmp straight to "draw the attached hangar model, hide the lid", skipping the
         * facing and range tests, so the interior also draws from inside the bay or behind. */
        static const uint8_t q_jge[6] = { 0x0F, 0x8D, 0x49, 0x01, 0x00, 0x00 }, q_jmp[6] = { 0xE9, 0x6C, 0x01, 0x00, 0x00, 0x90 };
        static const uint8_t t_jge[6] = { 0x0F, 0x8D, 0x3F, 0x01, 0x00, 0x00 }, t_jmp[6] = { 0xE9, 0x62, 0x01, 0x00, 0x00, 0x90 };
        n += patch_bytes(0x43F8FD, q_jge, q_jmp, 6, "hangar portal quad");
        n += patch_bytes(0x42BECD, t_jge, t_jmp, 6, "hangar portal tri");
        n += patch_bytes(0x48A4C1, JE_0C, NOP2, 2, "hangar caps (draw 1)");
        n += patch_bytes(0x48DF31, JE_0C, NOP2, 2, "hangar caps (draw 2)");
    }
    return n;
}
