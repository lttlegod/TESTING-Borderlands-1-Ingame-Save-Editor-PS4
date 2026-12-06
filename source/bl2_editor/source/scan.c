// scan.c - finds Unreal's name table (GNames) and object table (GObjects) inside
// the running game and writes the results to /data/GoldHEN/bl1_scan.txt
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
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
        g_names_addr = 0; g_diag_n = 0;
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
}
