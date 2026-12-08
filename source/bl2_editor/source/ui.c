#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include "bl2.h"
#include "ui.h"
#include "style.h"

static int g_pe_slot = 64;   /* replaced by the slot the probe finds (bl1_pe_slot.txt) */
#define PC_MYHUD       0x8C0
#define HUD_CANVAS     0x270
#define CV_FONT        0x60
#define CV_CLIPX       0x70
#define CV_CLIPY       0x74
#define CV_DEFAULT_TEX 0xC0

typedef void (*ProcessEvent_t)(void* self, void* fn, void* parms, void* result);

/* tiny file logger so problems can be diagnosed without a PC */
void bl1_probe_install(void** vt, int which, void (*patch_ptr)(uint64_t at, uint64_t value));
void bl1_log(const char* fmt, ...) {
    FILE* f = fopen("/data/GoldHEN/bl1_log.txt", "a");
    if (!f) return;
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fclose(f);
}

static ProcessEvent_t g_orig_pe;
static void** g_hud_vtable;
static uintptr_t g_fn_postrender, g_fn_setpos, g_fn_setcolor, g_fn_drawtext, g_fn_drawtile, g_fn_textsize;
static uintptr_t g_font;
static volatile uint32_t g_postrender_seen;
static UiDraw g_draw_cb;

typedef struct { uint16_t* data; int32_t count, max; } FString;
static uint16_t g_wbuf[256];

static FString fstr(const char* s) {
    int n = 0;
    while (s[n] && n < 255) { g_wbuf[n] = (uint8_t)s[n]; n++; }
    g_wbuf[n] = 0;
    FString f = {g_wbuf, n + 1, n + 1};
    return f;
}

static void pe(uintptr_t obj, uintptr_t fn, void* parms) {
    ProcessEvent_t f = (ProcessEvent_t)(*(void***)obj)[g_pe_slot];
    f((void*)obj, (void*)fn, parms, NULL);
}

static uintptr_t g_cv;
void ui_color(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (style_text_on()) { Rgb t = style_text(); r = (uint8_t)(t.r * 255); g = (uint8_t)(t.g * 255); b = (uint8_t)(t.b * 255); }
    uint8_t p[4] = {r, g, b, a}; pe(g_cv, g_fn_setcolor, p);
}
static void setpos(float x, float y) {
    struct { float x, y, z; } p = {x, y, 0}; pe(g_cv, g_fn_setpos, &p);
}
void ui_rect(float x, float y, float w, float h, float r, float g, float b, float a) {
    uintptr_t tex = *(uintptr_t*)(g_cv + CV_DEFAULT_TEX);
    if (!tex) return;
    /* Borderlands 1's DrawTile has no colour parameter: colour comes from SetDrawColor */
    uint8_t c[4] = {(uint8_t)(r * 255.0f), (uint8_t)(g * 255.0f), (uint8_t)(b * 255.0f), (uint8_t)(a * 255.0f)};
    pe(g_cv, g_fn_setcolor, c);
    setpos(x, y);
    struct __attribute__((packed)) { uintptr_t tex; float xl, yl, u, v, ul, vl; } p;
    memset(&p, 0, sizeof(p));
    p.tex = tex; p.xl = w; p.yl = h; p.u = 0; p.v = 0; p.ul = 1; p.vl = 1;
    pe(g_cv, g_fn_drawtile, &p);
}
void ui_text(float x, float y, const char* s, float scale) {
    setpos(x, y);
    struct __attribute__((packed)) {
        FString text; uint32_t cr; float xs, ys; uint8_t render_info[40]; uint8_t plane; uint8_t pad[3];
    } p;
    memset(&p, 0, sizeof(p));
    p.text = fstr(s); p.cr = 0; p.xs = scale * style_scale(); p.ys = scale * style_scale();
    p.render_info[0] = 0x02;
    pe(g_cv, g_fn_drawtext, &p);
}
float ui_text_width(const char* s, float scale) {
    struct __attribute__((packed)) { FString str; float xl, yl; } p;
    memset(&p, 0, sizeof(p));
    p.str = fstr(s);
    pe(g_cv, g_fn_textsize, &p);
    return p.xl * scale * style_scale();
}
float ui_screen_w(void) { return *(float*)(g_cv + CV_CLIPX); }
float ui_screen_h(void) { return *(float*)(g_cv + CV_CLIPY); }

static int32_t g_canvas_param = 0;

static void draw_on_canvas(uintptr_t cv) {
    static int busy;
    if (busy || !cv || !g_draw_cb) return;
    busy = 1;
    g_cv = cv;
    uintptr_t old_font = *(uintptr_t*)(cv + CV_FONT);
    uintptr_t font = style_font() ? style_font() : g_font;
    if (font) *(uintptr_t*)(cv + CV_FONT) = font;
    g_draw_cb();
    *(uintptr_t*)(cv + CV_FONT) = old_font;
    busy = 0;
}

/* second route: the game's HUD object (its PostRender takes no parameter; the canvas is a member) */
static ProcessEvent_t g_orig_pe_hud;
static uintptr_t g_fn_hud_postrender;
static int32_t g_hud_canvas_off = -1;
static volatile uint32_t g_hud_hits;
static void __attribute__((force_align_arg_pointer)) hud_pe_hook(void* self, void* fn, void* parms, void* result) {
    g_orig_pe_hud(self, fn, parms, result);
    if ((uintptr_t)fn != g_fn_hud_postrender || !g_draw_cb || g_hud_canvas_off < 0) return;
    uintptr_t cv = *(uintptr_t*)((uintptr_t)self + g_hud_canvas_off);
    g_hud_hits++;
    if (g_hud_hits == 1 || g_hud_hits % 3600 == 0) bl1_log("HUD PostRender hit #%u canvas=0x%lx\n", (unsigned)g_hud_hits, (unsigned long)cv);
    draw_on_canvas(cv);
}

static void __attribute__((force_align_arg_pointer)) vpc_pe_hook(void* self, void* fn, void* parms, void* result) {
    static uint32_t hook_calls;
    static uintptr_t seen[120];
    static int nseen;
    hook_calls++;
    {
        int found = 0;
        for (int i = 0; i < nseen; i++) if (seen[i] == (uintptr_t)fn) { found = 1; break; }
        if (!found && nseen < 120) {
            seen[nseen++] = (uintptr_t)fn;
            bl1_log("PE new function #%d: %s (0x%lx) on object 0x%lx, call #%u\n", nseen, bl2_object_name((uintptr_t)fn), (unsigned long)fn, (unsigned long)self, (unsigned)hook_calls);
        }
        if (hook_calls % 20000 == 0) bl1_log("PE total calls=%u postrender hits=%u\n", (unsigned)hook_calls, (unsigned)g_postrender_seen);
    }
    g_orig_pe(self, fn, parms, result);
    int is_pr = ((uintptr_t)fn == g_fn_postrender) || (fn && strcmp(bl2_object_name((uintptr_t)fn), "PostRender") == 0);
    if (!is_pr || !parms || !g_draw_cb) return;
    g_postrender_seen++;
    uintptr_t cv = *(uintptr_t*)((uintptr_t)parms + ((uintptr_t)fn == g_fn_postrender ? g_canvas_param : 0));
    if (g_postrender_seen == 1 || g_postrender_seen % 3600 == 0) bl1_log("PostRender hit #%u canvas=0x%lx\n", (unsigned)g_postrender_seen, (unsigned long)cv);
    if (!cv) return;
    draw_on_canvas(cv);
}

int ui_install(UiDraw cb, void (*patch_ptr)(uint64_t at, uint64_t value)) {
    g_draw_cb = cb;
    if (g_hud_vtable) return 0;
    int slot_known = 0;
    {
        FILE* sf = fopen("/data/GoldHEN/bl1_pe_slot.txt", "r");
        char sl[32] = {0};
        if (sf) { if (fgets(sl, sizeof(sl), sf)) g_pe_slot = atoi(sl); fclose(sf); }
        slot_known = (sf && g_pe_slot > 0);
        bl1_log(slot_known ? "ui_install: using ProcessEvent slot %d\n" : "ui_install: ProcessEvent slot unknown, starting the probe\n", g_pe_slot);
    }
    uintptr_t vpc = bl2_find_instance("WillowGameViewportClient");
    if (!vpc) { bl1_log("ui_install: no WillowGameViewportClient instance\n"); return -2; }
    g_fn_postrender = bl2_find_function("WillowGameViewportClient", "PostRender");
    g_canvas_param  = bl2_param_offset(g_fn_postrender, "Canvas");
    if (g_canvas_param < 0) { bl1_log("ui_install: PostRender has no Canvas parameter\n"); return -4; }
    g_fn_setpos     = bl2_find_function("Canvas", "SetPos");
    g_fn_setcolor   = bl2_find_function("Canvas", "SetDrawColor");
    g_fn_drawtext   = bl2_find_function("Canvas", "DrawText");
    g_fn_drawtile   = bl2_find_function("Canvas", "DrawTile");
    g_fn_textsize   = bl2_find_function("Canvas", "TextSize");
    g_font          = bl2_find_object("Font", "Font_Willowbody_18pt");
    if (!g_font) g_font = bl2_find_object("Font", "MediumFont");
    if (!g_fn_postrender || !g_fn_setpos || !g_fn_setcolor || !g_fn_drawtext || !g_fn_drawtile || !g_fn_textsize) {
        bl1_log("ui_install: missing function postrender=%lx setpos=%lx setcolor=%lx drawtext=%lx drawtile=%lx textsize=%lx\n", (unsigned long)g_fn_postrender, (unsigned long)g_fn_setpos, (unsigned long)g_fn_setcolor, (unsigned long)g_fn_drawtext, (unsigned long)g_fn_drawtile, (unsigned long)g_fn_textsize);
        return -3;
    }
    void** vt = *(void***)vpc;
    g_hud_vtable = vt;
    if (!slot_known) {
        /* PROBE MODE: count calls through every UObject virtual slot to find ProcessEvent (no drawing yet) */
        bl1_probe_install(vt, 0, patch_ptr);
        uintptr_t hud = bl2_find_instance("WillowHUD");
        if (hud) { void** hvt = *(void***)hud; if (hvt != vt) bl1_probe_install(hvt, 1, patch_ptr); }
        bl1_log("ui_install: probe running - wait for the 'found the game event slot' message, then restart the game\n");
        return 0;
    }
    g_orig_pe = (ProcessEvent_t)vt[g_pe_slot];
    patch_ptr((uint64_t)&vt[g_pe_slot], (uint64_t)&vpc_pe_hook);
    {
        /* the engine keeps its own pointer to the real viewport: make sure that object's class is hooked too */
        uintptr_t eng = bl2_find_instance("WillowGameEngine");
        int32_t gvo = bl2_prop_offset("Engine", "GameViewport");
        uintptr_t gv = (eng && gvo >= 0) ? *(uintptr_t*)(eng + gvo) : 0;
        if (gv && gv != vpc) {
            void** vt2 = *(void***)gv;
            if (vt2 != vt && (ProcessEvent_t)vt2[g_pe_slot] == g_orig_pe) patch_ptr((uint64_t)&vt2[g_pe_slot], (uint64_t)&vpc_pe_hook);
        }
    }
    {
        const char* hud_names[2] = {"WillowHUD", "HUD"};
        uintptr_t hud = 0; const char* hud_owner = NULL;
        for (int i = 0; i < 2 && !g_fn_hud_postrender; i++) {
            uintptr_t f = bl2_find_function(hud_names[i], "PostRender");
            if (f) { g_fn_hud_postrender = f; hud_owner = hud_names[i]; }
        }
        g_hud_canvas_off = bl2_prop_offset("HUD", "Canvas");
        if (hud_owner) hud = bl2_find_instance(hud_owner);
        if (!hud) hud = bl2_find_instance("WillowHUD");
        bl1_log("ui_install: HUD route: PostRender fn=0x%lx (owner %s) Canvas offset=%d instance=0x%lx\n", (unsigned long)g_fn_hud_postrender,
                hud_owner ? hud_owner : "none", g_hud_canvas_off, (unsigned long)hud);
        if (g_fn_hud_postrender && g_hud_canvas_off >= 0 && hud) {
            void** hvt = *(void***)hud;
            if (hvt != vt) {
                g_orig_pe_hud = (ProcessEvent_t)hvt[g_pe_slot];
                patch_ptr((uint64_t)&hvt[g_pe_slot], (uint64_t)&hud_pe_hook);
            }
        }
    }
    bl1_log("ui_install ok: vpc=0x%lx vtable=0x%lx orig_pe=0x%lx hook=0x%lx canvas_param=%d font=0x%lx postrender_fn=0x%lx\n", (unsigned long)vpc, (unsigned long)vt, (unsigned long)g_orig_pe, (unsigned long)&vpc_pe_hook, g_canvas_param, (unsigned long)g_font, (unsigned long)g_fn_postrender);
    return 0;
}

void ui_uninstall(void (*restore)(void)) { if (g_hud_vtable && restore) restore(); g_hud_vtable = NULL; }
