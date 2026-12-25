/*
 * hv_osk.c - EL2 Always-On-Top On-Screen Keyboard on MediaTek DISP_OVL0 Layer 3
 *
 * Draws directly into LK's hardware overlay framebuffer (0xB7C38000, 800x1280 ARGB8888),
 * which DISP_OVL0 alpha-blends in hardware on top of Windows GOP Layer 0 (0xB7850000).
 * Transparent pixels (0x00000000) pass Windows through untouched; opaque pixels (0xFFxxxxxx)
 * render cleanly above UEFI, Windows Setup, OOBE, WinRE, Login, and Desktop without flicker.
 *
 * Touch contacts landing on [KB] or on the visible OSK panel are intercepted before reaching
 * Windows and translated into real USB HID Keyboard reports (Report ID 4).
 */
#include "hv_vtouch.h"

#define OSK_FB_BASE     0xB7C38000ULL
#define OVL_SRC_CON     0x1400B02CULL
#define OVL_L0_CON      0x1400B030ULL
#define OVL_L3_CON      0x1400B090ULL
#define OVL_L3_SIZE     0x1400B098ULL
#define OVL_L3_OFF      0x1400B09CULL
#define OVL_L3_PITCH    0x1400B0A4ULL
#define OVL_L3_ADDR     0x1400BFA0ULL

/* Floating [KB] toggle pill (top-right corner) */
#define BTN_X0          712U
#define BTN_Y0          8U
#define BTN_X1          792U
#define BTN_Y1          52U

/* Bottom OSK panel geometry (800 x 400 px) */
#define OSK_Y0          880U
#define OSK_ROW_Y0      888U
#define OSK_ROW_H       72U
#define OSK_ROW_STEP    78U

/* Colors (0xAARRGGBB; strictly 0x00000000 transparent or 0xFFxxxxxx opaque) */
#define C_TRANS         0x00000000U
#define C_PANEL_BG      0xFF101520U
#define C_ACCENT        0xFF4CC9F0U
#define C_ACCENT_DIM    0xFF667788U
#define C_BTN_OFF       0xFF1A2436U
#define C_BTN_ON        0xFF1E6FA8U
#define C_KEY_BG        0xFF232C3DU
#define C_KEY_SPEC      0xFF1B2332U
#define C_KEY_SF10      0xFF7A4414U
#define C_KEY_ENT       0xFF1A5A46U
#define C_KEY_CLOSE     0xFF64202AU
#define C_KEY_MOD_ON    0xFF1F6FA8U
#define C_KEY_DOWN      0xFF3A8FD6U
#define C_KEY_BORDER    0xFF394760U
#define C_TEXT          0xFFF4F7FFU
#define C_TEXT_DIM      0xFF9FB0C8U

/* USB HID modifier bits */
#define MOD_LCTRL       0x01U
#define MOD_LSHIFT      0x02U
#define MOD_LALT        0x04U
#define MOD_LGUI        0x08U

enum {
    K_NORM      = 0,
    K_MOD       = 1,    /* hid = MOD_* bitmask (sticky toggle) */
    K_SF10      = 2,    /* Shift+F10 macro */
    K_CLOSE     = 3,    /* hide OSK */
    K_INV_SHIFT = 4,    /* unshifted sends LShift+hid (':'), shifted sends plain hid (';') */
};

struct osk_key {
    uint16_t x0, x1;
    uint8_t  row;
    uint8_t  kind;
    uint8_t  hid;
    uint8_t  style;     /* 0=normal, 1=spec, 2=sf10, 3=enter, 4=close */
    const char *lbl;
    const char *shf;
};

static const struct osk_key kKeys[] = {
    /* Row 0: Control / Macro bar (x = 4..796, gap = 4) */
    {   4, 102, 0, K_SF10,  0x43, 2, "S+F10", "S+F10" },
    { 106, 166, 0, K_NORM,  0x29, 1, "ESC",   "ESC"   },
    { 170, 230, 0, K_NORM,  0x2B, 1, "TAB",   "TAB"   },
    { 234, 294, 0, K_MOD,   MOD_LGUI,  1, "WIN", "WIN" },
    { 298, 358, 0, K_MOD,   MOD_LCTRL, 1, "CTL", "CTL" },
    { 362, 422, 0, K_MOD,   MOD_LALT,  1, "ALT", "ALT" },
    { 426, 486, 0, K_NORM,  0x4C, 1, "DEL",   "DEL"   },
    { 490, 548, 0, K_NORM,  0x50, 1, "<",     "<"     },
    { 552, 610, 0, K_NORM,  0x52, 1, "^",     "^"     },
    { 614, 672, 0, K_NORM,  0x51, 1, "v",     "v"     },
    { 676, 734, 0, K_NORM,  0x4F, 1, ">",     ">"     },
    { 738, 796, 0, K_CLOSE, 0x00, 4, "X",     "X"     },

    /* Row 1: Numbers & symbols (12 x 62 px, gap = 4, x = 6..794) */
    {   6,  68, 1, K_NORM,  0x1E, 0, "1", "!" },
    {  72, 134, 1, K_NORM,  0x1F, 0, "2", "@" },
    { 138, 200, 1, K_NORM,  0x20, 0, "3", "#" },
    { 204, 266, 1, K_NORM,  0x21, 0, "4", "$" },
    { 270, 332, 1, K_NORM,  0x22, 0, "5", "%" },
    { 336, 398, 1, K_NORM,  0x23, 0, "6", "^" },
    { 402, 464, 1, K_NORM,  0x24, 0, "7", "&" },
    { 468, 530, 1, K_NORM,  0x25, 0, "8", "*" },
    { 534, 596, 1, K_NORM,  0x26, 0, "9", "(" },
    { 600, 662, 1, K_NORM,  0x27, 0, "0", ")" },
    { 666, 728, 1, K_NORM,  0x2D, 0, "-", "_" },
    { 732, 794, 1, K_NORM,  0x2E, 0, "=", "+" },

    /* Row 2: QWERTY top + path slashes (12 x 62 px, x = 6..794) */
    {   6,  68, 2, K_NORM,  0x14, 0, "q", "Q" },
    {  72, 134, 2, K_NORM,  0x1A, 0, "w", "W" },
    { 138, 200, 2, K_NORM,  0x08, 0, "e", "E" },
    { 204, 266, 2, K_NORM,  0x15, 0, "r", "R" },
    { 270, 332, 2, K_NORM,  0x17, 0, "t", "T" },
    { 336, 398, 2, K_NORM,  0x1C, 0, "y", "Y" },
    { 402, 464, 2, K_NORM,  0x18, 0, "u", "U" },
    { 468, 530, 2, K_NORM,  0x0C, 0, "i", "I" },
    { 534, 596, 2, K_NORM,  0x12, 0, "o", "O" },
    { 600, 662, 2, K_NORM,  0x13, 0, "p", "P" },
    { 666, 728, 2, K_NORM,  0x31, 0, "\\", "|" },
    { 732, 794, 2, K_NORM,  0x38, 0, "/", "?" },

    /* Row 3: Home row + ':' + '\'' + BS (12 x 62 px, x = 6..794) */
    {   6,  68, 3, K_NORM,      0x04, 0, "a",  "A"  },
    {  72, 134, 3, K_NORM,      0x16, 0, "s",  "S"  },
    { 138, 200, 3, K_NORM,      0x07, 0, "d",  "D"  },
    { 204, 266, 3, K_NORM,      0x09, 0, "f",  "F"  },
    { 270, 332, 3, K_NORM,      0x0A, 0, "g",  "G"  },
    { 336, 398, 3, K_NORM,      0x0B, 0, "h",  "H"  },
    { 402, 464, 3, K_NORM,      0x0D, 0, "j",  "J"  },
    { 468, 530, 3, K_NORM,      0x0E, 0, "k",  "K"  },
    { 534, 596, 3, K_NORM,      0x0F, 0, "l",  "L"  },
    { 600, 662, 3, K_INV_SHIFT, 0x33, 0, ":",  ";"  },
    { 666, 728, 3, K_NORM,      0x34, 0, "'",  "\"" },
    { 732, 794, 3, K_NORM,      0x2A, 1, "BS", "BS" },

    /* Row 4: Shift, bottom letters, comma, Space, dot, Enter (x = 4..796) */
    {   4,  82, 4, K_MOD,  MOD_LSHIFT, 1, "SHF", "SHF" },
    {  86, 142, 4, K_NORM, 0x1D, 0, "z",   "Z"   },
    { 146, 202, 4, K_NORM, 0x1B, 0, "x",   "X"   },
    { 206, 262, 4, K_NORM, 0x06, 0, "c",   "C"   },
    { 266, 322, 4, K_NORM, 0x19, 0, "v",   "V"   },
    { 326, 382, 4, K_NORM, 0x05, 0, "b",   "B"   },
    { 386, 442, 4, K_NORM, 0x11, 0, "n",   "N"   },
    { 446, 502, 4, K_NORM, 0x10, 0, "m",   "M"   },
    { 506, 554, 4, K_NORM, 0x36, 0, ",",   "<"   },
    { 558, 666, 4, K_NORM, 0x2C, 1, "SPC", "SPC" },
    { 670, 718, 4, K_NORM, 0x37, 0, ".",   ">"   },
    { 722, 796, 4, K_NORM, 0x28, 3, "ENT", "ENT" },
};

#define NKEYS ((uint32_t)(sizeof kKeys / sizeof kKeys[0]))

static struct {
    uint32_t visible;
    uint32_t ready;
    uint32_t prev_pass_mask;
    uint8_t  mod_latch;
    uint8_t  held_mod;
    uint8_t  held_key;
    int32_t  grab_id;
    int32_t  active_key;
} osk;

/* ------------------------------------------------------------------ Layer 3 drawing */

static void fill_rect(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t col)
{
    volatile uint32_t *fb = (volatile uint32_t *)OSK_FB_BASE;
    if (x1 > HV_FB_W) x1 = HV_FB_W;
    if (y1 > HV_FB_H) y1 = HV_FB_H;
    for (uint32_t y = y0; y < y1; ++y) {
        volatile uint32_t *row = fb + y * HV_FB_W;
        for (uint32_t x = x0; x < x1; ++x) row[x] = col;
    }
}

static void draw_border(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, uint32_t t, uint32_t col)
{
    fill_rect(x0, y0, x1, y0 + t, col);
    fill_rect(x0, y1 - t, x1, y1, col);
    fill_rect(x0, y0, x0 + t, y1, col);
    fill_rect(x1 - t, y0, x1, y1, col);
}

static uint32_t str_len(const char *s)
{
    uint32_t n = 0;
    while (s[n]) ++n;
    return n;
}

static void draw_label_centered(uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1,
                                const char *s, uint32_t fg)
{
    volatile uint32_t *fb = (volatile uint32_t *)OSK_FB_BASE;
    uint32_t len = str_len(s);
    uint32_t scale = 2U;
    uint32_t cw = 8U * scale;
    uint32_t tw = len * cw;
    uint32_t th = 8U * scale;
    uint32_t w = x1 - x0, h = y1 - y0;
    uint32_t px = x0 + (w > tw ? (w - tw) / 2U : 0U);
    uint32_t py = y0 + (h > th ? (h - th) / 2U : 0U);

    for (uint32_t i = 0; i < len; ++i) {
        const uint8_t *g = hv_fb_glyph(s[i]);
        uint32_t cx0 = px + i * cw;
        for (uint32_t r = 0; r < 8U; ++r) {
            uint8_t bits = g[r];
            if (!bits) continue;
            for (uint32_t c = 0; c < 8U; ++c) {
                if (!(bits & (0x80U >> c))) continue;
                uint32_t x = cx0 + c * scale;
                uint32_t y = py + r * scale;
                if (x + 1U >= HV_FB_W || y + 1U >= HV_FB_H) continue;
                fb[y * HV_FB_W + x]             = fg;
                fb[y * HV_FB_W + x + 1U]        = fg;
                fb[(y + 1U) * HV_FB_W + x]      = fg;
                fb[(y + 1U) * HV_FB_W + x + 1U] = fg;
            }
        }
    }
}

static void draw_kb_button(void)
{
    uint32_t bg = osk.visible ? C_BTN_ON : C_BTN_OFF;
    uint32_t bd = osk.visible ? C_TEXT : (osk.ready ? C_ACCENT : C_ACCENT_DIM);
    uint32_t fg = osk.ready || osk.visible ? C_TEXT : C_TEXT_DIM;
    fill_rect(BTN_X0, BTN_Y0, BTN_X1, BTN_Y1, bg);
    draw_border(BTN_X0, BTN_Y0, BTN_X1, BTN_Y1, 2U, bd);
    draw_label_centered(BTN_X0, BTN_Y0, BTN_X1, BTN_Y1, "KB", fg);
    hv_dsb();
}

static uint32_t key_y0(uint32_t row) { return OSK_ROW_Y0 + row * OSK_ROW_STEP; }

static void draw_key(uint32_t idx, int pressed)
{
    const struct osk_key *k = &kKeys[idx];
    uint32_t y0 = key_y0(k->row), y1 = y0 + OSK_ROW_H;
    uint32_t bg = C_KEY_BG;
    uint32_t bd = C_KEY_BORDER;

    if (k->style == 1U) bg = C_KEY_SPEC;
    else if (k->style == 2U) bg = C_KEY_SF10;
    else if (k->style == 3U) bg = C_KEY_ENT;
    else if (k->style == 4U) bg = C_KEY_CLOSE;

    if (k->kind == K_MOD && (osk.mod_latch & k->hid)) {
        bg = C_KEY_MOD_ON;
        bd = C_ACCENT;
    }
    if (pressed) {
        bg = C_KEY_DOWN;
        bd = C_TEXT;
    }

    const char *label = (osk.mod_latch & MOD_LSHIFT) ? k->shf : k->lbl;
    fill_rect(k->x0, y0, k->x1, y1, bg);
    draw_border(k->x0, y0, k->x1, y1, 2U, bd);
    draw_label_centered(k->x0, y0, k->x1, y1, label, C_TEXT);
}

static void draw_panel(void)
{
    fill_rect(0U, OSK_Y0, HV_FB_W, HV_FB_H, C_PANEL_BG);
    fill_rect(0U, OSK_Y0, HV_FB_W, OSK_Y0 + 2U, C_ACCENT);
    for (uint32_t i = 0; i < NKEYS; ++i) {
        draw_key(i, (int32_t)i == osk.active_key);
    }
    hv_dsb();
}

static void clear_panel(void)
{
    fill_rect(0U, OSK_Y0, HV_FB_W, HV_FB_H, C_TRANS);
    hv_dsb();
}

/* ------------------------------------------------------------------ Touch filter & key dispatch */

static void release_active_key(void)
{
    if (osk.active_key < 0) return;
    uint32_t idx = (uint32_t)osk.active_key;
    uint8_t hm = osk.held_mod;
    uint8_t hk = osk.held_key;
    osk.active_key = -1;
    osk.held_mod = 0;
    osk.held_key = 0;

    if (hk) {
        if (hm) hv_vtouch_key_report(hm, 0U);
        hv_vtouch_key_report(0U, 0U);
    }

    if (osk.visible) {
        if (osk.mod_latch) {
            osk.mod_latch = 0;
            draw_panel();
        } else {
            draw_key(idx, 0);
            hv_dsb();
        }
    } else {
        osk.mod_latch = 0;
    }
}

static void set_visible(uint32_t vis)
{
    if (osk.visible == vis) return;
    release_active_key();
    osk.mod_latch = 0;
    osk.visible = vis;
    if (vis) draw_panel();
    else clear_panel();
    draw_kb_button();
}

static int32_t hit_test_key(uint32_t x, uint32_t y)
{
    for (uint32_t i = 0; i < NKEYS; ++i) {
        uint32_t y0 = key_y0(kKeys[i].row);
        if (x >= kKeys[i].x0 && x < kKeys[i].x1 && y >= y0 && y < y0 + OSK_ROW_H) {
            return (int32_t)i;
        }
    }
    return -1;
}

static void remove_contact(struct vt_frame *f, uint32_t idx)
{
    for (uint32_t j = idx + 1U; j < f->n; ++j) f->p[j - 1U] = f->p[j];
    --f->n;
}

static int in_kb_button(uint32_t x, uint32_t y)
{
    return x >= BTN_X0 && x < BTN_X1 && y >= BTN_Y0 && y < BTN_Y1;
}

/* Called from hv_gt9110.c deliver() with hv_vt_lock held */
void hv_osk_filter(struct vt_frame *f)
{
    /* 1. If a finger is currently interacting with [KB] or OSK, swallow it until lifted */
    if (osk.grab_id >= 0) {
        int found = 0;
        for (uint32_t i = 0; i < f->n; ) {
            if ((int32_t)f->p[i].id == osk.grab_id) {
                found = 1;
                remove_contact(f, i);
            } else {
                ++i;
            }
        }
        if (!found) {
            release_active_key();
            osk.grab_id = -1;
        }
    }

    /* 2. Check for a fresh finger-down on [KB] or on the visible OSK panel */
    if (osk.grab_id < 0) {
        for (uint32_t i = 0; i < f->n; ) {
            uint32_t id = f->p[i].id & 0x1FU;
            uint32_t px = f->p[i].x, py = f->p[i].y;
            int fresh = !(osk.prev_pass_mask & (1U << id));

            if (fresh && in_kb_button(px, py)) {
                osk.grab_id = (int32_t)f->p[i].id;
                remove_contact(f, i);
                set_visible(osk.visible ^ 1U);
                break;
            }
            if (fresh && osk.visible && py >= OSK_Y0) {
                osk.grab_id = (int32_t)f->p[i].id;
                remove_contact(f, i);
                int32_t ki = hit_test_key(px, py);
                if (ki >= 0) {
                    const struct osk_key *k = &kKeys[ki];
                    if (k->kind == K_CLOSE) {
                        set_visible(0U);
                    } else if (k->kind == K_MOD) {
                        osk.mod_latch ^= k->hid;
                        if (k->hid == MOD_LSHIFT) draw_panel();
                        else { draw_key((uint32_t)ki, 0); hv_dsb(); }
                    } else {
                        uint8_t m = osk.mod_latch;
                        if (k->kind == K_SF10) {
                            m = MOD_LSHIFT;
                        } else if (k->kind == K_INV_SHIFT) {
                            m ^= MOD_LSHIFT;
                        }
                        osk.active_key = ki;
                        osk.held_mod = m;
                        osk.held_key = k->hid;
                        draw_key((uint32_t)ki, 1);
                        hv_dsb();
                        if (m) hv_vtouch_key_report(m, 0U);
                        hv_vtouch_key_report(m, k->hid);
                    }
                }
                break;
            }
            ++i;
        }
    }

    /* 3. Track contact IDs currently passed through to Windows */
    uint32_t mask = 0;
    for (uint32_t i = 0; i < f->n; ++i) mask |= (1U << (f->p[i].id & 0x1FU));
    osk.prev_pass_mask = mask;
}

void hv_osk_set_ready(int ready)
{
    uint32_t r = ready ? 1U : 0U;
    if (osk.ready == r) return;
    osk.ready = r;
    if (!r) {
        release_active_key();
        osk.grab_id = -1;
        osk.prev_pass_mask = 0;
    }
    draw_kb_button();
}

void hv_osk_init(void)
{
    osk.visible = 0;
    osk.ready = 0;
    osk.prev_pass_mask = 0;
    osk.mod_latch = 0;
    osk.held_mod = 0;
    osk.held_key = 0;
    osk.grab_id = -1;
    osk.active_key = -1;

    /* Clear entire Layer 3 surface to transparent black before showing [KB] */
    fill_rect(0U, 0U, HV_FB_W, HV_FB_H, C_TRANS);
    hv_dsb();

#ifndef HV_QEMU_TEST
    /* Ensure DISP_OVL0 Layer 3 is enabled at 0xB7C38000 with per-pixel alpha blending */
    uint32_t src_con = rd32(OVL_SRC_CON);
    uint32_t l3_addr = rd32(OVL_L3_ADDR);
    if (l3_addr != (uint32_t)OSK_FB_BASE || !(src_con & (1U << 3))) {
        uint32_t l0_fmt = rd32(OVL_L0_CON) & ~0x1FFU;
        wr32(OVL_L3_CON,   l0_fmt | (1U << 8) | 0xFFU);
        wr32(OVL_L3_SIZE,  (HV_FB_H << 16) | HV_FB_W);
        wr32(OVL_L3_OFF,   0U);
        wr32(OVL_L3_PITCH, HV_FB_W * 4U);
        wr32(OVL_L3_ADDR,  (uint32_t)OSK_FB_BASE);
        wr32(OVL_SRC_CON,  src_con | (1U << 3));
    } else {
        wr32(OVL_L3_CON,   (rd32(OVL_L3_CON) & ~0x1FFU) | (1U << 8) | 0xFFU);
        wr32(OVL_L3_PITCH, rd32(OVL_L3_PITCH) & ~(1U << 28));
    }
    hv_dsb();
#endif

    draw_kb_button();
}
