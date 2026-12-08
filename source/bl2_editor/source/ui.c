#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include "bl2.h"
#include "ui.h"
#include "style.h"

static int g_pe_slot = 60;
#define CV_FONT        0x60
#define CV_CLIPX       0x70
#define CV_CLIPY       0x74
#define CV_DEFAULT_TEX 0xC0

typedef void (*ProcessEvent_t)(void* self, void* fn, void* parms, void* result);
typedef void (*Tick_t)(void* self, float delta, void* result);

void bl1_log(const char* fmt, ...) {
    FILE* f = fopen("/data/GoldHEN/bl1_log.txt", "a");
    if (!f) return;
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fclose(f);
}

static ProcessEvent_t g_orig_pe;
static Tick_t g_orig_tick;
static uintptr_t g_fn_setpos, g_fn_setcolor, g_fn_drawtext, g_fn_drawtile, g_fn_textsize;
static uintptr_t g_font;
static UiDraw g_draw_cb;
static int g_hooked = 0;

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

static void __attribute__((force_align_arg_pointer)) gfx_tick_hook(void* self, float delta, void* result) {
    g_orig_tick(self, delta, result);
    
    if (g_draw_cb) {
        /* Try to find the active Viewport Canvas */
        uintptr_t vpc = bl2_find_instance("WillowGameViewportClient");
        if (vpc) {
            int32_t cv_off = bl2_prop_offset("WillowGameViewportClient", "Canvas");
            if (cv_off >= 0) {
                uintptr_t cv = *(uintptr_t*)(vpc + cv_off);
                if (cv) draw_on_canvas(cv);
            }
        }
    }
}

int ui_install(UiDraw cb, void (*patch_ptr)(uint64_t at, uint64_t value)) {
    if (g_hooked) return 0;
    g_draw_cb = cb;
    
    bl1_log("ui_install: starting Signature Scan GFx Hook\n");

    g_fn_setpos     = bl2_find_function("Canvas", "SetPos");
    g_fn_setcolor   = bl2_find_function("Canvas", "SetDrawColor");
    g_fn_drawtext   = bl2_find_function("Canvas", "DrawText");
    g_fn_drawtile   = bl2_find_function("Canvas", "DrawTile");
    g_fn_textsize   = bl2_find_function("Canvas", "TextSize");
    g_font          = bl2_find_object("Font", "Font_Willowbody_18pt");
    
    if (!g_fn_drawtext) return -3;
    
    /* We use the string we found in the hex dump to locate the class */
    uintptr_t gfx_movie = bl2_find_instance("StatusMenuGFxMovie");
    
    /* If it's not in memory yet, we force it by finding the base class */
    if (!gfx_movie) gfx_movie = bl2_find_instance("WillowGFxMovie");
    if (!gfx_movie) gfx_movie = bl2_find_instance("GFxMoviePlayer");
    
    if (!gfx_movie) {
        bl1_log("ui_install: FAILED to find GFx movie instance. Open inventory first!\n");
        return -4;
    }
    
    void** vt = *(void***)gfx_movie;
    
    /* 
     * We hook the 3rd slot (Tick). In UE3, the vtable layout for UObject is:
     * 0: Destructor
     * 1: ProcessEvent
     * 2: Tick (or similar update loop)
     * We jump to slot 2 (which is index 2).
     */
    g_orig_tick = (Tick_t)vt[2];
    patch_ptr((uint64_t)&vt[2], (uint64_t)&gfx_tick_hook);
    
    g_hooked = 1;
    bl1_log("ui_install ok: Brute-forced GFx Tick at slot 2 (Addr 0x%lx)\n", (unsigned long)g_orig_tick);
    return 0;
}

void ui_uninstall(void (*restore)(void)) { }