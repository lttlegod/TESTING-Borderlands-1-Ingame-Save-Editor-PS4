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

void bl1_probe_install(void** vt, int which, void (*patch_ptr)(uint64_t at, uint64_t value));
void bl1_log(const char* fmt, ...) {
    FILE* f = fopen("/data/GoldHEN/bl1_log.txt", "a");
    if (!f) return;
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fclose(f);
}

static ProcessEvent_t g_orig_pe;
static void** g_hud_vtable;
static uintptr_t g_fn_setpos, g_fn_setcolor, g_fn_drawtext, g_fn_textsize;
static uintptr_t g_font;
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
void ui_color(uint8_t r, uint8_t g, uint8_t b, uint8_t a) { }
static void setpos(float x, float y) { }
void ui_rect(float x, float y, float w, float h, float r, float g, float b, float a) { }
void ui_text(float x, float y, const char* s, float scale) { }
float ui_text_width(const char* s, float scale) { return 0; }
float ui_screen_w(void) { return 1920; }
float ui_screen_h(void) { return 1080; }

static uintptr_t g_fn_postrender;
static int32_t g_canvas_param = 0;
static volatile uint32_t g_postrender_seen;

static void __attribute__((force_align_arg_pointer)) vpc_pe_hook(void* self, void* fn, void* parms, void* result) {
    g_orig_pe(self, fn, parms, result);
    
    /* We are now looking for the game's internal text drawing function */
    if (fn && strstr(bl2_object_name((uintptr_t)fn), "DrawText") != NULL) {
        bl1_log("FOUND TEXT FUNCTION: %s (0x%lx) on object 0x%lx\n", bl2_object_name((uintptr_t)fn), (unsigned long)fn, (unsigned long)self);
    }
    
    int is_pr = ((uintptr_t)fn == g_fn_postrender);
    if (!is_pr || !parms || !g_draw_cb) return;
    g_postrender_seen++;
    uintptr_t cv = *(uintptr_t*)((uintptr_t)parms + g_canvas_param);
    if (g_postrender_seen == 1) bl1_log("VPC PostRender hit #1 canvas=0x%lx\n", (unsigned long)cv);
}

int ui_install(UiDraw cb, void (*patch_ptr)(uint64_t at, uint64_t value)) {
    g_draw_cb = cb;
    if (g_hud_vtable) return 0;
    
    bl1_log("ui_install: starting DrawText probe\n");

    uintptr_t vpc = bl2_find_instance("WillowGameViewportClient");
    if (!vpc) { bl1_log("ui_install: no WillowGameViewportClient instance\n"); return -2; }
    
    g_fn_postrender = bl2_find_function("WillowGameViewportClient", "PostRender");
    g_canvas_param  = bl2_param_offset(g_fn_postrender, "Canvas");
    
    void** vt = *(void***)vpc;
    g_hud_vtable = vt;
    
    g_orig_pe = (ProcessEvent_t)vt[g_pe_slot];
    patch_ptr((uint64_t)&vt[g_pe_slot], (uint64_t)&vpc_pe_hook);
    
    bl1_log("ui_install ok: vpc=0x%lx vtable=0x%lx orig_pe=0x%lx hook=0x%lx canvas_param=%d\n", (unsigned long)vpc, (unsigned long)vt, (unsigned long)g_orig_pe, (unsigned long)&vpc_pe_hook, g_canvas_param);
    return 0;
}

void ui_uninstall(void (*restore)(void)) { if (g_hud_vtable && restore) restore(); g_hud_vtable = NULL; }
