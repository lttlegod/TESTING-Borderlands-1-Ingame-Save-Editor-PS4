// scan.c (v4) - vtable slot probe.
// Wraps the game's virtual-function slots with tiny counting trampolines (they jump straight on to the
// real function, so behaviour is unchanged) and logs which slots are hot and what their arguments look
// like. The hot slot whose 2nd argument is a "Function" object is Unreal's ProcessEvent.
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include "plugin_common.h"
#include <orbis/libkernel.h>

void bl1_log(const char* fmt, ...);

#define TMP_FILE "/data/GoldHEN/bl1_scan.tmp"
#define O_NAME   0x48
#define O_CLASS  0x50
#define NSLOT    68
#define PROBE_TOTAL (NSLOT * 2)

static int      g_tmp = -1;
static uint64_t g_probe_base = 0;
static uint64_t g_names_data = 0;
static int32_t  g_names_count = 0;

/* safe read: the kernel copies the bytes into a scratch file and fails with an error instead of crashing */
static bool rd(uint64_t addr, void* out, size_t n) {
    if (g_tmp < 0 || !addr || !n || n > 0x1000) return false;
    if (sceKernelPwrite(g_tmp, (const void*)addr, n, 0) != (s64)n) return false;
    return sceKernelPread(g_tmp, out, n, 0) == (s64)n;
}

static bool get_name(int32_t idx, char* out, size_t n) {
    out[0] = 0;
    if (idx < 0 || idx >= g_names_count) return false;
    uint64_t e = 0;
    if (!rd(g_names_data + (uint64_t)idx * 8, &e, 8) || !e) return false;
    uint8_t b[0x80];
    if (!rd(e, b, sizeof(b))) return false;
    size_t k = 0;
    for (; k + 1 < n && 0x10 + k < sizeof(b) && b[0x10 + k]; k++) out[k] = (char)b[0x10 + k];
    out[k] = 0;
    return k > 0;
}

__attribute__((used, visibility("hidden"))) uint64_t bl1_cnt[PROBE_TOTAL];
__attribute__((used, visibility("hidden"))) uint64_t bl1_a1[PROBE_TOTAL];
__attribute__((used, visibility("hidden"))) uint64_t bl1_a2[PROBE_TOTAL];
__attribute__((used, visibility("hidden"))) void*    bl1_orig[PROBE_TOTAL];

#define TR(I) __attribute__((naked, visibility("hidden"))) static void tr_##I(void) { __asm__ volatile( \
    "mov %rdi, bl1_a1+" #I "*8(%rip)\n\t" \
    "mov %rsi, bl1_a2+" #I "*8(%rip)\n\t" \
    "lock incq bl1_cnt+" #I "*8(%rip)\n\t" \
    "jmp *bl1_orig+" #I "*8(%rip)\n\t"); }
TR(0)
TR(1)
TR(2)
TR(3)
TR(4)
TR(5)
TR(6)
TR(7)
TR(8)
TR(9)
TR(10)
TR(11)
TR(12)
TR(13)
TR(14)
TR(15)
TR(16)
TR(17)
TR(18)
TR(19)
TR(20)
TR(21)
TR(22)
TR(23)
TR(24)
TR(25)
TR(26)
TR(27)
TR(28)
TR(29)
TR(30)
TR(31)
TR(32)
TR(33)
TR(34)
TR(35)
TR(36)
TR(37)
TR(38)
TR(39)
TR(40)
TR(41)
TR(42)
TR(43)
TR(44)
TR(45)
TR(46)
TR(47)
TR(48)
TR(49)
TR(50)
TR(51)
TR(52)
TR(53)
TR(54)
TR(55)
TR(56)
TR(57)
TR(58)
TR(59)
TR(60)
TR(61)
TR(62)
TR(63)
TR(64)
TR(65)
TR(66)
TR(67)
TR(68)
TR(69)
TR(70)
TR(71)
TR(72)
TR(73)
TR(74)
TR(75)
TR(76)
TR(77)
TR(78)
TR(79)
TR(80)
TR(81)
TR(82)
TR(83)
TR(84)
TR(85)
TR(86)
TR(87)
TR(88)
TR(89)
TR(90)
TR(91)
TR(92)
TR(93)
TR(94)
TR(95)
TR(96)
TR(97)
TR(98)
TR(99)
TR(100)
TR(101)
TR(102)
TR(103)
TR(104)
TR(105)
TR(106)
TR(107)
TR(108)
TR(109)
TR(110)
TR(111)
TR(112)
TR(113)
TR(114)
TR(115)
TR(116)
TR(117)
TR(118)
TR(119)
TR(120)
TR(121)
TR(122)
TR(123)
TR(124)
TR(125)
TR(126)
TR(127)
TR(128)
TR(129)
TR(130)
TR(131)
TR(132)
TR(133)
TR(134)
TR(135)
static void (*const g_tramp[PROBE_TOTAL])(void) = {
tr_0, tr_1, tr_2, tr_3, tr_4, tr_5, tr_6, tr_7,
tr_8, tr_9, tr_10, tr_11, tr_12, tr_13, tr_14, tr_15,
tr_16, tr_17, tr_18, tr_19, tr_20, tr_21, tr_22, tr_23,
tr_24, tr_25, tr_26, tr_27, tr_28, tr_29, tr_30, tr_31,
tr_32, tr_33, tr_34, tr_35, tr_36, tr_37, tr_38, tr_39,
tr_40, tr_41, tr_42, tr_43, tr_44, tr_45, tr_46, tr_47,
tr_48, tr_49, tr_50, tr_51, tr_52, tr_53, tr_54, tr_55,
tr_56, tr_57, tr_58, tr_59, tr_60, tr_61, tr_62, tr_63,
tr_64, tr_65, tr_66, tr_67, tr_68, tr_69, tr_70, tr_71,
tr_72, tr_73, tr_74, tr_75, tr_76, tr_77, tr_78, tr_79,
tr_80, tr_81, tr_82, tr_83, tr_84, tr_85, tr_86, tr_87,
tr_88, tr_89, tr_90, tr_91, tr_92, tr_93, tr_94, tr_95,
tr_96, tr_97, tr_98, tr_99, tr_100, tr_101, tr_102, tr_103,
tr_104, tr_105, tr_106, tr_107, tr_108, tr_109, tr_110, tr_111,
tr_112, tr_113, tr_114, tr_115, tr_116, tr_117, tr_118, tr_119,
tr_120, tr_121, tr_122, tr_123, tr_124, tr_125, tr_126, tr_127,
tr_128, tr_129, tr_130, tr_131, tr_132, tr_133, tr_134, tr_135,
};

static volatile int g_probe_thread_started = 0;
static const char* g_probe_label[2] = {"viewport", "HUD"};

static bool probe_name_of(uint64_t obj, char* nm, size_t nn, char* cn, size_t cnn) {
    nm[0] = cn[0] = 0;
    if (obj < 0x10000 || obj > 0x7fffffffffffULL) return false;
    uint8_t o[0x58];
    if (!rd(obj, o, sizeof(o))) return false;
    int32_t idx; uint64_t cls;
    memcpy(&idx, o + O_NAME, 4); memcpy(&cls, o + O_CLASS, 8);
    get_name(idx, nm, nn);
    uint8_t c[0x58];
    if (cls > 0x10000 && rd(cls, c, sizeof(c))) { int32_t ci; memcpy(&ci, c + O_NAME, 4); get_name(ci, cn, cnn); }
    return true;
}

static void* probe_thread(void* arg) {
    (void)arg;
    g_tmp = sceKernelOpen(TMP_FILE, 0x200 | 0x002, 0777);
    uint8_t t[16];
    if (!g_probe_base || !rd(g_probe_base + 0x21A5EB0ULL, t, 16)) { bl1_log("probe: cannot read the name table header\n"); scePthreadExit(NULL); return NULL; }
    memcpy(&g_names_data, t, 8); memcpy(&g_names_count, t + 8, 4);
    bl1_log("probe: names=%d, watching %d slots per vtable\n", g_names_count, NSLOT - 1);
    static uint64_t prev[PROBE_TOTAL], snap[PROBE_TOTAL];
    for (int round = 1; round <= 14; round++) {
        sceKernelUsleep(5000000u);
        bl1_log("---- probe round %d ----\n", round);
        for (int i = 0; i < PROBE_TOTAL; i++) {
            uint64_t c = bl1_cnt[i];
            if (c == prev[i]) continue;
            char nm[64], cn[64];
            bool ok = probe_name_of(bl1_a2[i], nm, sizeof(nm), cn, sizeof(cn));
            bl1_log("  %s slot %d: +%lu calls (total %lu)  arg1=0x%lx arg2=0x%lx  [arg2 name=%s class=%s]\n", g_probe_label[i / NSLOT], i % NSLOT,
                    (unsigned long)(c - prev[i]), (unsigned long)c, (unsigned long)bl1_a1[i], (unsigned long)bl1_a2[i], ok ? nm : "?", ok ? cn : "?");
            prev[i] = c;
        }
        /* decide: the busiest slot whose 2nd argument is a "Function" object is ProcessEvent */
        int best = -1; unsigned long bestn = 0;
        for (int i = 0; i < PROBE_TOTAL; i++) {
            uint64_t dc = bl1_cnt[i] - snap[i];
            snap[i] = bl1_cnt[i];
            if (dc < 20) continue;
            char nm[64], cn[64];
            if (probe_name_of(bl1_a2[i], nm, sizeof(nm), cn, sizeof(cn)) && strcmp(cn, "Function") == 0 && dc > bestn) { best = i % NSLOT; bestn = (unsigned long)dc; }
        }
        if (best > 0) {
            bl1_log("probe: FOUND ProcessEvent = vtable slot %d (%lu calls this round)\n", best, bestn);
            FILE* ff = fopen("/data/GoldHEN/bl1_pe_slot.txt", "w");
            if (ff) { fprintf(ff, "%d\n", best); fclose(ff); }
            NotifyStatic(TEX_ICON_SYSTEM, "BL1: found the game event slot - restart the game");
            break;
        }
    }
    bl1_log("probe finished\n");
    if (g_tmp >= 0) sceKernelClose(g_tmp);
    scePthreadExit(NULL);
    return NULL;
}

void bl1_probe_install(void** vt, int which, void (*patch_ptr)(uint64_t at, uint64_t value)) {
    if (!vt || which < 0 || which > 1 || !patch_ptr) return;
    for (int k = 1; k < NSLOT; k++) {
        if (!vt[k]) continue;
        int i = which * NSLOT + k;
        bl1_orig[i] = vt[k];
        patch_ptr((uint64_t)&vt[k], (uint64_t)g_tramp[i]);
    }
    bl1_log("probe: hooked %s vtable 0x%lx\n", g_probe_label[which], (unsigned long)vt);
    if (!g_probe_thread_started) {
        g_probe_thread_started = 1;
        OrbisPthread th;
        scePthreadCreate(&th, NULL, probe_thread, NULL, "bl1_probe");
    }
}

void bl1_scan_start(uint64_t base) { g_probe_base = base; }
