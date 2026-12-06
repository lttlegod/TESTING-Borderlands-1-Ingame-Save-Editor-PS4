// scan.c - finds Unreal's name table (GNames) and object table (GObjects) inside
// the running game and writes the results to /data/GoldHEN/bl1_scan.txt
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "plugin_common.h"
#include <orbis/libkernel.h>

#define SCAN_FILE "/data/GoldHEN/bl1_scan.txt"
#define TMP_FILE  "/data/GoldHEN/bl1_scan.tmp"
#define SCAN_SPAN 0x10000000ULL
#define CHUNK     0x40000
#define STEP      (CHUNK - 16)
#define PAGE      0x1000

/* object layout used by the Borderlands 2 plugin (checked, not assumed) */
#define O_OUTER 0x40
#define O_NAME  0x48
#define O_CLASS 0x50

static int   g_tmp = -1;
static FILE* g_log = NULL;

#define LOG(...) do { final_printf(__VA_ARGS__); if (g_log) { fprintf(g_log, __VA_ARGS__); fflush(g_log); } } while (0)

/* Safe read of another address: the kernel copies the bytes into a scratch
   file and fails with an error (instead of crashing) when the address is bad. */
static bool rd(uint64_t addr, void* out, size_t n) {
    if (g_tmp < 0 || !addr || !n || n > CHUNK) return false;
    if (sceKernelPwrite(g_tmp, (const void*)addr, n, 0) != (s64)n) return false;
    return sceKernelPread(g_tmp, out, n, 0) == (s64)n;
}

static uint64_t g_names_data = 0;
static int32_t  g_names_count = 0;
static int      g_name_off = -1;
static bool     g_name_wide = false;
static uint64_t g_names_addr = 0;

/* does the text 'want' sit at b+off, either as plain bytes or as 16-bit characters? */
static bool match_at(const uint8_t* b, size_t len, int off, bool wide, const char* want) {
    size_t L = strlen(want);
    size_t step = wide ? 2 : 1;
    if (off + (L + 1) * step > len) return false;
    for (size_t i = 0; i <= L; i++) {
        if (b[off + i * step] != (uint8_t)want[i]) return false;
        if (wide && b[off + i * step + 1] != 0) return false;
    }
    return true;
}

/* returns the string offset (and sets *wide) if the entry at e starts with 'want' */
static int name_off_of(uint64_t e, const char* want, bool* wide) {
    uint8_t b[0x60];
    if (!e || !rd(e, b, sizeof(b))) return -1;
    for (int off = 0x04; off <= 0x30; off += 4) {
        if (match_at(b, sizeof(b), off, false, want)) { *wide = false; return off; }
        if (match_at(b, sizeof(b), off, true, want))  { *wide = true;  return off; }
    }
    return -1;
}

static bool get_name(int32_t idx, char* out, size_t n) {
    out[0] = 0;
    if (g_name_off < 0 || idx < 0 || idx >= g_names_count) return false;
    uint64_t e = 0;
    if (!rd(g_names_data + (uint64_t)idx * 8, &e, 8) || !e) return false;
    uint8_t b[0x80];
    if (!rd(e, b, sizeof(b))) return false;
    size_t step = g_name_wide ? 2 : 1, k = 0;
    for (; k + 1 < n && g_name_off + (k + 1) * step <= sizeof(b) && b[g_name_off + k * step]; k++)
        out[k] = (char)b[g_name_off + k * step];
    out[k] = 0;
    return k > 0;
}

static bool is_gnames(const uint8_t* t, int* nameoff, bool* wide) {
    uint64_t p; int32_t cnt, mx;
    memcpy(&p, t, 8); memcpy(&cnt, t + 8, 4); memcpy(&mx, t + 12, 4);
    if (p < 0x10000 || (p & 7) || cnt < 3000 || cnt > 800000 || mx < cnt || mx > cnt * 4 + 4096) return false;
    uint64_t e[3];
    if (!rd(p, e, sizeof(e))) return false;
    bool w0 = false, w1 = false;
    int o0 = name_off_of(e[0], "None", &w0);
    if (o0 < 0) return false;
    if (name_off_of(e[1], "ByteProperty", &w1) != o0 || w1 != w0) return false;
    *nameoff = o0; *wide = w0;
    return true;
}

static bool is_gobjects(const uint8_t* t, uint64_t self, int* valid_out) {
    uint64_t p; int32_t cnt, mx;
    memcpy(&p, t, 8); memcpy(&cnt, t + 8, 4); memcpy(&mx, t + 12, 4);
    if (self == g_names_addr) return false;
    if (p < 0x10000 || (p & 7) || cnt < 20000 || cnt > 3000000 || mx < cnt || mx > cnt * 4 + 4096) return false;
    uint64_t ptrs[48];
    if (!rd(p, ptrs, sizeof(ptrs))) return false;
    int nonnull = 0, valid = 0;
    for (int i = 0; i < 48; i++) {
        if (!ptrs[i]) continue;
        nonnull++;
        uint8_t o[0x60];
        if (!rd(ptrs[i], o, sizeof(o))) continue;
        int32_t nm; uint64_t cls;
        memcpy(&nm, o + O_NAME, 4); memcpy(&cls, o + O_CLASS, 8);
        if (nm < 0 || nm >= g_names_count || !cls) continue;
        uint8_t c[0x60];
        if (!rd(cls, c, sizeof(c))) continue;
        int32_t cn; memcpy(&cn, c + O_NAME, 4);
        if (cn < 0 || cn >= g_names_count) continue;
        valid++;
    }
    *valid_out = valid;
    return nonnull >= 12 && valid >= 10;
}

/* mode 0: look for GNames, mode 1: look for GObjects. Returns hits logged. */
static int g_diag_n = 0;
static uint64_t g_gobj_addr = 0;
static int scan_pass(uint64_t base, int mode) {
    static uint8_t buf[CHUNK];
    int hits = 0;
    for (uint64_t a = base; a < base + SCAN_SPAN && hits < 6; a += STEP) {
        if (!rd(a, buf, CHUNK)) {
            memset(buf, 0, sizeof(buf));
            bool any = false;
            for (size_t off = 0; off < CHUNK; off += PAGE)
                if (rd(a + off, buf + off, PAGE)) any = true;
            if (!any) continue;
        }
        for (size_t i = 0; i + 16 <= CHUNK && hits < 6; i += 8) {
            uint64_t p; int32_t cnt;
            memcpy(&p, buf + i, 8); memcpy(&cnt, buf + i + 8, 4);
            if (p < 0x10000 || cnt < 3000) continue;
            uint64_t self = a + i;
            if (mode == 0) {
                int off; bool wide = false;
                if (is_gnames(buf + i, &off, &wide)) {
                    LOG("GNAMES  addr=0x%lx  offset_from_base=0x%lx  count=%d  string_offset=0x%x  wide=%d  data=0x%lx\n",
                        (unsigned long)self, (unsigned long)(self - base), cnt, off, wide, (unsigned long)p);
                    if (!g_names_addr) { g_names_addr = self; g_names_data = p; g_names_count = cnt; g_name_off = off; g_name_wide = wide; }
                    hits++;
                } else {
                    /* diagnostics: array-looking things whose first entry we can read */
                    int32_t mx; memcpy(&mx, buf + i + 12, 4);
                    if ((p & 7) == 0 && cnt <= 800000 && mx >= cnt && mx <= cnt * 4 + 4096 && g_diag_n < 14) {
                        uint64_t e0;
                        uint8_t hb[0x30];
                        if (rd(p, &e0, 8) && e0 && rd(e0, hb, sizeof(hb))) {
                            g_diag_n++;
                            char hx[0x30 * 3 + 1];
                            for (int q = 0; q < 0x30; q++) snprintf(hx + q * 3, 4, "%02x ", hb[q]);
                            LOG("  near-miss at 0x%lx count=%d first entry bytes: %s\n", (unsigned long)self, cnt, hx);
                        }
                    }
                }
            } else {
                int valid;
                bool isg = is_gobjects(buf + i, self, &valid);
                if (!isg && g_diag_n < 6 && self != g_names_addr) {
                    int32_t mx; memcpy(&mx, buf + i + 12, 4);
                    uint64_t pp[8];
                    if ((p & 7) == 0 && cnt <= 3000000 && mx >= cnt && mx <= cnt * 4 + 4096 && rd(p, pp, sizeof(pp))) {
                        int shown = 0;
                        for (int k = 1; k < 8 && shown < 2; k++) {
                            uint8_t ob2[0x70];
                            if (!pp[k] || !rd(pp[k], ob2, sizeof(ob2))) continue;
                            char hx[0x70 * 3 + 1];
                            for (int q = 0; q < 0x70; q++) snprintf(hx + q * 3, 4, "%02x ", ob2[q]);
                            LOG("  obj-near-miss table=0x%lx count=%d obj[%d]=0x%lx bytes: %s\n", (unsigned long)self, cnt, k, (unsigned long)pp[k], hx);
                            shown++;
                        }
                        if (shown) g_diag_n++;
                    }
                }
                if (isg) {
                    if (!g_gobj_addr) g_gobj_addr = self;
                    LOG("GOBJECTS addr=0x%lx  offset_from_base=0x%lx  count=%d  valid_samples=%d/48  data=0x%lx\n",
                        (unsigned long)self, (unsigned long)(self - base), cnt, valid, (unsigned long)p);
                    uint64_t ptrs[24];
                    if (rd(p, ptrs, sizeof(ptrs))) {
                        int shown = 0;
                        for (int k = 0; k < 24 && shown < 6; k++) {
                            uint8_t o[0x60], c[0x60];
                            if (!ptrs[k] || !rd(ptrs[k], o, sizeof(o))) continue;
                            int32_t nm; uint64_t cls;
                            memcpy(&nm, o + O_NAME, 4); memcpy(&cls, o + O_CLASS, 8);
                            if (!cls || !rd(cls, c, sizeof(c))) continue;
                            int32_t cn; memcpy(&cn, c + O_NAME, 4);
                            char n1[48], n2[48];
                            get_name(nm, n1, sizeof(n1)); get_name(cn, n2, sizeof(n2));
                            LOG("    sample obj[%d] name=%s class=%s\n", k, n1, n2);
                            shown++;
                        }
                    }
                    hits++;
                }
            }
        }
    }
    return hits;
}

static void check_class_names(void) {
    static const char* want[] = {
        "WillowPlayerController", "WillowPlayerReplicationInfo", "WillowGameViewportClient",
        "WillowGameEngine", "PersistentLevel", "ExperienceResourcePool", "Canvas",
        "HealthPool", "AmmoPool", "Pawn", "WillowPawn", "WillowPlayerPawn", "ProcessEvent"
    };
    int nw = (int)(sizeof(want) / sizeof(want[0]));
    int found[16]; for (int i = 0; i < nw; i++) found[i] = -1;
    uint64_t ptrs[512];
    for (int32_t base = 0; base < g_names_count; base += 512) {
        int n = g_names_count - base < 512 ? g_names_count - base : 512;
        if (!rd(g_names_data + (uint64_t)base * 8, ptrs, (size_t)n * 8)) continue;
        for (int k = 0; k < n; k++) {
            if (!ptrs[k]) continue;
            uint8_t b[0x80];
            if (!rd(ptrs[k], b, sizeof(b))) continue;
            for (int w = 0; w < nw; w++) {
                if (found[w] >= 0) continue;
                if (match_at(b, sizeof(b), g_name_off, g_name_wide, want[w])) found[w] = base + k;
            }
        }
    }
    for (int w = 0; w < nw; w++) LOG("NAME %-30s index=%d\n", want[w], found[w]);
}

static void log_regions(uint64_t base) {
    uint8_t t[8];
    uint64_t start = 0; bool in = false;
    int runs = 0;
    for (uint64_t a = base; a <= base + SCAN_SPAN; a += PAGE) {
        bool ok = a < base + SCAN_SPAN && rd(a, t, 8);
        if (ok && !in) { start = a; in = true; }
        if (!ok && in) {
            if (runs < 40) LOG("  readable 0x%lx - 0x%lx (%lu KB)\n", (unsigned long)start, (unsigned long)a, (unsigned long)((a - start) >> 10));
            runs++; in = false;
        }
    }
    LOG("  %d readable regions between 0x%lx and 0x%lx\n", runs, (unsigned long)base, (unsigned long)(base + SCAN_SPAN));
}


/* ------------------------------------------------------------------ */
/* Reflection dump: lists the properties/functions of the classes the   */
/* menu needs, so every offset can be read from the game itself.        */
/* ------------------------------------------------------------------ */
typedef struct { uint64_t addr; int32_t name; int32_t cname; uint64_t cls; uint64_t outer; } Obj;
static Obj* g_objs = NULL;
static int  g_nobjs = 0;
static FILE* g_dump = NULL;

#define DLOG(...) do { if (g_dump) { fprintf(g_dump, __VA_ARGS__); fflush(g_dump); } } while (0)

static uint64_t g_ck[8192]; static int32_t g_cv[8192];
static int32_t class_name_of(uint64_t cls) {
    if (!cls) return -1;
    uint32_t h = (uint32_t)((cls >> 4) * 2654435761u) & 8191;
    for (int probe = 0; probe < 8192; probe++, h = (h + 1) & 8191) {
        if (g_ck[h] == cls) return g_cv[h];
        if (!g_ck[h]) {
            uint8_t o[0x58]; int32_t nm = -1;
            if (rd(cls, o, sizeof(o))) memcpy(&nm, o + O_NAME, 4);
            g_ck[h] = cls; g_cv[h] = nm;
            return nm;
        }
    }
    return -1;
}

static bool load_objects(uint64_t gobj_addr) {
    uint8_t t[16]; uint64_t p; int32_t cnt;
    if (!rd(gobj_addr, t, 16)) return false;
    memcpy(&p, t, 8); memcpy(&cnt, t + 8, 4);
    if (cnt <= 0 || cnt > 3000000) return false;
    free(g_objs);
    g_objs = (Obj*)malloc(sizeof(Obj) * (size_t)cnt);
    if (!g_objs) return false;
    memset(g_ck, 0, sizeof(g_ck));
    g_nobjs = 0;
    static uint64_t ptrs[512];
    for (int32_t b = 0; b < cnt; b += 512) {
        int n = cnt - b < 512 ? cnt - b : 512;
        if (!rd(p + (uint64_t)b * 8, ptrs, (size_t)n * 8)) continue;
        for (int k = 0; k < n; k++) {
            if (!ptrs[k]) continue;
            uint8_t o[0x58];
            if (!rd(ptrs[k], o, sizeof(o))) continue;
            Obj* ob = &g_objs[g_nobjs++];
            ob->addr = ptrs[k];
            memcpy(&ob->name, o + O_NAME, 4);
            memcpy(&ob->cls, o + O_CLASS, 8);
            memcpy(&ob->outer, o + O_OUTER, 8);
            ob->cname = class_name_of(ob->cls);
        }
    }
    return g_nobjs > 0;
}

static void resolve_names(const char** want, int n, int32_t* out) {
    for (int i = 0; i < n; i++) out[i] = -1;
    static uint64_t ptrs[512];
    for (int32_t base = 0; base < g_names_count; base += 512) {
        int c = g_names_count - base < 512 ? g_names_count - base : 512;
        if (!rd(g_names_data + (uint64_t)base * 8, ptrs, (size_t)c * 8)) continue;
        for (int k = 0; k < c; k++) {
            if (!ptrs[k]) continue;
            uint8_t b[0x80];
            if (!rd(ptrs[k], b, sizeof(b))) continue;
            for (int w = 0; w < n; w++)
                if (out[w] < 0 && match_at(b, sizeof(b), g_name_off, g_name_wide, want[w])) out[w] = base + k;
        }
    }
}

static void dump_children(uint64_t owner, int maxlines) {
    int lines = 0;
    for (int i = 0; i < g_nobjs && lines < maxlines; i++) {
        if (g_objs[i].outer != owner) continue;
        char n1[64], n2[64];
        get_name(g_objs[i].name, n1, sizeof(n1));
        get_name(g_objs[i].cname, n2, sizeof(n2));
        uint8_t b[0x90];
        int32_t v[5] = {-1, -1, -1, -1, -1};
        if (rd(g_objs[i].addr, b, sizeof(b))) {
            memcpy(&v[0], b + 0x70, 4); memcpy(&v[1], b + 0x74, 4); memcpy(&v[2], b + 0x78, 4);
            memcpy(&v[3], b + 0x7C, 4); memcpy(&v[4], b + 0x80, 4);
        }
        DLOG("    %-36s %-18s @0x%lx  [70]=%d [74]=%d [78]=%d [7c]=%d [80]=%d\n",
             n1, n2, (unsigned long)g_objs[i].addr, v[0], v[1], v[2], v[3], v[4]);
        lines++;
    }
}

static uint64_t find_class(int32_t nm, int32_t n_class) {
    for (int i = 0; i < g_nobjs; i++)
        if (g_objs[i].name == nm && g_objs[i].cname == n_class) return g_objs[i].addr;
    return 0;
}
static uint64_t find_func(uint64_t owner, int32_t nm, int32_t n_function) {
    for (int i = 0; i < g_nobjs; i++)
        if (g_objs[i].name == nm && g_objs[i].cname == n_function && g_objs[i].outer == owner) return g_objs[i].addr;
    return 0;
}
static uint64_t find_instance(int32_t n_cls) {
    char nm[64];
    for (int i = 0; i < g_nobjs; i++) {
        if (g_objs[i].cname != n_cls) continue;
        get_name(g_objs[i].name, nm, sizeof(nm));
        if (strncmp(nm, "Default__", 9) == 0) continue;
        return g_objs[i].addr;
    }
    return 0;
}

static void dump_vtable(const char* label, uint64_t obj, uint64_t base) {
    uint64_t vt = 0;
    if (!obj || !rd(obj, &vt, 8) || !vt) { DLOG("  %s: no instance\n", label); return; }
    uint64_t ent[24];
    DLOG("  %s: object=0x%lx vtable=0x%lx\n", label, (unsigned long)obj, (unsigned long)vt);
    if (!rd(vt + 56 * 8, ent, sizeof(ent))) return;
    for (int k = 0; k < 24; k++) DLOG("    vtable[%d] = 0x%lx (base+0x%lx)\n", 56 + k, (unsigned long)ent[k], (unsigned long)(ent[k] - base));
    uint8_t code[48];
    if (rd(ent[8], code, sizeof(code))) {
        char hx[48 * 3 + 1];
        for (int q = 0; q < 48; q++) snprintf(hx + q * 3, 4, "%02x ", code[q]);
        DLOG("    code at vtable[64]: %s\n", hx);
    }
}

static void dump_reflection(uint64_t base) {
    static const char* k_classes[] = {
        "Canvas", "WillowGameViewportClient", "Engine", "Player", "Controller", "PlayerController",
        "WillowPlayerController", "Pawn", "WillowPawn", "WillowPlayerPawn", "Weapon", "WillowWeapon",
        "WillowPlayerReplicationInfo", "ResourcePool", "WillowInventoryManager", "InventoryManager"
    };
    static const char* k_funcs[] = { "SetPos", "SetDrawColor", "DrawText", "DrawTile", "TextSize", "PostRender" };
    static const char* k_extra[] = { "Class", "Function", "Canvas", "WillowGameViewportClient", "WillowGameEngine", "WillowPlayerController" };
    int nc = (int)(sizeof(k_classes) / sizeof(k_classes[0]));
    int nf = (int)(sizeof(k_funcs) / sizeof(k_funcs[0]));
    int ne = (int)(sizeof(k_extra) / sizeof(k_extra[0]));
    int32_t idx_c[16], idx_f[8], idx_e[8];

    g_dump = fopen("/data/GoldHEN/bl1_dump.txt", "w");
    DLOG("bl1 reflection dump: names=%d objects_header_ok\n", g_names_count);
    if (!load_objects(g_gobj_addr)) { DLOG("could not load GObjects at 0x%lx\n", (unsigned long)g_gobj_addr); if (g_dump) fclose(g_dump); g_dump = NULL; return; }
    DLOG("loaded %d objects\n", g_nobjs);
    resolve_names(k_classes, nc, idx_c);
    resolve_names(k_funcs, nf, idx_f);
    resolve_names(k_extra, ne, idx_e);
    int32_t n_class = idx_e[0], n_function = idx_e[1];
    DLOG("class-name index=%d function-name index=%d\n", n_class, n_function);

    for (int c = 0; c < nc; c++) {
        uint64_t cls = idx_c[c] >= 0 ? find_class(idx_c[c], n_class) : 0;
        DLOG("\n== class %s (name idx %d) object=0x%lx\n", k_classes[c], idx_c[c], (unsigned long)cls);
        if (cls) dump_children(cls, 400);
    }

    uint64_t canvas = idx_c[0] >= 0 ? find_class(idx_c[0], n_class) : 0;
    uint64_t vpc    = idx_c[1] >= 0 ? find_class(idx_c[1], n_class) : 0;
    for (int f = 0; f < nf; f++) {
        uint64_t owner = (f == 5) ? vpc : canvas;
        uint64_t fn = (idx_f[f] >= 0 && owner) ? find_func(owner, idx_f[f], n_function) : 0;
        DLOG("\n== function %s object=0x%lx\n", k_funcs[f], (unsigned long)fn);
        if (fn) dump_children(fn, 60);
    }

    DLOG("\n== vtables (slot 64 is where the Borderlands 2 plugin expects ProcessEvent)\n");
    dump_vtable("Canvas instance", idx_e[2] >= 0 ? find_instance(idx_e[2]) : 0, base);
    dump_vtable("ViewportClient instance", idx_e[3] >= 0 ? find_instance(idx_e[3]) : 0, base);
    dump_vtable("GameEngine instance", idx_e[4] >= 0 ? find_instance(idx_e[4]) : 0, base);
    dump_vtable("PlayerController instance", idx_e[5] >= 0 ? find_instance(idx_e[5]) : 0, base);

    uint64_t cv = idx_e[2] >= 0 ? find_instance(idx_e[2]) : 0;
    uint8_t cb[0x120];
    if (cv && rd(cv, cb, sizeof(cb))) {
        DLOG("\n== Canvas instance bytes (0x%lx)\n", (unsigned long)cv);
        for (int r = 0; r < 0x120; r += 16) {
            char hx[16 * 3 + 1];
            for (int q = 0; q < 16; q++) snprintf(hx + q * 3, 4, "%02x ", cb[r + q]);
            DLOG("  +0x%03x: %s\n", r, hx);
        }
    }
    DLOG("\ndump finished\n");
    if (g_dump) fclose(g_dump);
    g_dump = NULL;
    free(g_objs); g_objs = NULL; g_nobjs = 0;
}

static void* scan_thread(void* arg) {
    uint64_t base = (uint64_t)arg;
    g_log = fopen(SCAN_FILE, "w");
    g_tmp = sceKernelOpen(TMP_FILE, 0x200 | 0x002, 0777);
    LOG("bl1 scan start: base=0x%lx tmp_fd=%d log=%s\n", (unsigned long)base, g_tmp, g_log ? "ok" : "FAILED");
    bool done = false;
    for (int attempt = 1; attempt <= 8 && !done; attempt++) {
        sceKernelUsleep(attempt == 1 ? 60000000u : 45000000u);
        LOG("--- attempt %d ---\n", attempt);
        NotifyStatic(TEX_ICON_SYSTEM, "BL1 scan running...");
        g_names_addr = 0; g_gobj_addr = 0; g_diag_n = 0;
        if (attempt == 1) log_regions(base);
        int gn = scan_pass(base, 0);
        if (!gn) { LOG("GNames not found yet\n"); continue; }
        char s[48];
        for (int i = 0; i < 6; i++) { if (get_name(i, s, sizeof(s))) LOG("    name[%d]=%s\n", i, s); }
        check_class_names();
        g_diag_n = 0;
        int go = scan_pass(base, 1);
        if (!go) { LOG("GObjects not found yet\n"); continue; }
        done = true;
        dump_reflection(base);
    }
    LOG("scan finished (%s)\n", done ? "found both" : "NOT complete - see lines above");
    NotifyStatic(TEX_ICON_SYSTEM, done ? "BL1 scan done - read bl1_scan.txt" : "BL1 scan ended - read bl1_scan.txt");
    if (g_log) fclose(g_log);
    if (g_tmp >= 0) sceKernelClose(g_tmp);
    scePthreadExit(NULL);
    return NULL;
}

void bl1_scan_start(uint64_t base) {
    OrbisPthread t;
    scePthreadCreate(&t, NULL, scan_thread, (void*)base, "bl1_scan");
}ifyStatic(TEX_ICON_SYSTEM, done ? "BL1 scan done - read bl1_scan.txt" : "BL1 scan ended - read bl1_scan.txt");
    if (g_log) fclose(g_log);
    if (g_tmp >= 0) sceKernelClose(g_tmp);
    scePthreadExit(NULL);
    return NULL;
}

void bl1_scan_start(uint64_t base) {
    OrbisPthread t;
    scePthreadCreate(&t, NULL, scan_thread, (void*)base, "bl1_scan");
}
